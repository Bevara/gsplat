/*
 *  Readers of 3D Gaussian splats:
 *  - SPZ (Niantic), versions 1 to 3 (one gzip stream) and 4 (zstd streams);
 *  - .splat, the 32-byte records of the first web viewer;
 *  - PLY, as the original code writes it, and as PlayCanvas packs it.
 *
 *  Everything is checked against the size of the file before it is allocated.
 *  The smaller solvers have no expf, ldexpf or strtoull: they are not used.
 */
#include "gsplat.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "zstd.h"

#define SH_C0 0.28209479177387814f
#define INFLATE_MAX 0x40000000u /* 1 GB */

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static float rdf(const uint8_t *p)
{
	const uint32_t u = rd32(p);
	float f;
	memcpy(&f, &u, 4);
	return f;
}

void gs_free(GSplats *g)
{
	free(g->pos);
	free(g->rot);
	free(g->scale);
	free(g->rgba);
	free(g->sh);
	free(g->shf);
	memset(g, 0, sizeof(*g));
}

float gs_sh(const GSplats *g, uint32_t splat, int coeff, int channel)
{
	const size_t at = ((size_t)splat * (size_t)g->sh_coeffs + (size_t)coeff) * 3 + (size_t)channel;
	if (g->shf)
		return g->shf[at];
	if (g->sh_ends && (g->sh[at] == 0 || g->sh[at] == 255))
		return g->sh[at] ? 4.f : -4.f;
	return ((float)g->sh[at] + g->sh_offset) * g->sh_scale;
}

/* bytes_in_file: what one splat takes at least, times count, that the caller has checked */
static int alloc_splats(GSplats *g, uint32_t count)
{
	g->count = count;
	g->pos = malloc((size_t)count * 12);
	g->rot = malloc((size_t)count * 16);
	g->scale = malloc((size_t)count * 12);
	g->rgba = malloc((size_t)count * 16);
	return g->pos && g->rot && g->scale && g->rgba ? GS_OK : GS_ERR_MEMORY;
}

/* The axes, by their letters: left or right, up or down, front or back. */
static void set_axes(GSplats *g, const char *names)
{
	int k;
	for (k = 0; k < 3; k++)
	{
		const char c = names[k];
		g->right[k] = c == 'R' ? 1.f : c == 'L' ? -1.f : 0.f;
		g->up[k] = c == 'U' ? 1.f : c == 'D' ? -1.f : 0.f;
		g->front[k] = c == 'B' ? 1.f : c == 'F' ? -1.f : 0.f;
	}
}

static void set_rot(float *q, float w, float x, float y, float z)
{
	const float n = sqrtf(w * w + x * x + y * y + z * z);
	if (!(n > 0) || !(n < 1e30f))
	{
		q[0] = 1;
		q[1] = q[2] = q[3] = 0;
		return;
	}
	q[0] = w / n;
	q[1] = x / n;
	q[2] = y / n;
	q[3] = z / n;
}

static int coeffs_of_degree(int degree) { return (degree + 1) * (degree + 1) - 1; }

/* ---- SPZ ---------------------------------------------------------------- */

#define SPZ_MAGIC 0x5053474eu /* "NGSP" */
#define SPZ_COORDINATES 0xADBE0003u

typedef struct
{
	const uint8_t *at[6]; /* positions, alphas, colours, scales, rotations, harmonics */
	uint32_t version, count;
	int degree, bits, flags;
	uint32_t axes;
} Spz;

/* The records that follow the data: type, length, payload. Only the one that
 * names the axes matters here. */
static uint32_t spz_axes(const uint8_t *p, size_t n)
{
	while (n >= 8)
	{
		const uint32_t type = rd32(p), len = rd32(p + 4);
		if (len > n - 8)
			break;
		if (type == SPZ_COORDINATES && len >= 4)
			return rd32(p + 8);
		p += 8 + (size_t)len;
		n -= 8 + (size_t)len;
	}
	return 0;
}

static void spz_set_axes(GSplats *g, uint32_t id)
{
	static const char names[17][4] = {"RUB", "LDB", "RDB", "LUB", "RUB", "LDF", "RDF", "LUF", "RUF",
									  "LFD", "RFD", "LFU", "RFU", "LBD", "RBD", "LBU", "RBU"};
	set_axes(g, names[id <= 16 ? id : 0]);
}

static float half_float(uint32_t h)
{
	const float s = h & 0x8000 ? -1.f : 1.f, m = (float)(h & 0x3ff) / 1024.f;
	const int e = (int)(h >> 10 & 31);
	if (e == 31)
		return NAN;
	return e ? s * (1.f + m) * (float)(1u << e) / 32768.f : s * m / 16384.f;
}

static int spz_unpack(const Spz *z, GSplats *g)
{
	const int coeffs = coeffs_of_degree(z->degree);
	const float unit = 1.f / (float)(1u << z->bits);
	uint32_t i;
	int k, res = alloc_splats(g, z->count);
	if (res)
		return res;
	for (i = 0; i < z->count; i++)
	{
		const uint8_t *p = z->at[0] + (size_t)i * (z->version == 1 ? 6 : 9);
		const uint8_t *c = z->at[2] + (size_t)i * 3, *s = z->at[3] + (size_t)i * 3;
		for (k = 0; k < 3; k++)
		{
			if (z->version == 1)
				g->pos[i * 3 + k] = half_float(p[k * 2] | (uint32_t)p[k * 2 + 1] << 8);
			else
			{
				const int32_t v = (int32_t)(((uint32_t)p[k * 3] << 8) | ((uint32_t)p[k * 3 + 1] << 16) | ((uint32_t)p[k * 3 + 2] << 24)) >> 8;
				g->pos[i * 3 + k] = (float)v * unit;
			}
			g->scale[i * 3 + k] = (float)exp((float)s[k] / 16.f - 10.f);
			/* 0.15: the colours keep some room beyond black and white */
			g->rgba[i * 4 + k] = ((float)c[k] / 255.f - 0.5f) / 0.15f * SH_C0 + 0.5f;
		}
		g->rgba[i * 4 + 3] = (float)z->at[1][i] / 255.f;
		if (z->version >= 3)
		{
			/* the index of the largest, and the three others on 10 bits each */
			uint32_t v = rd32(z->at[4] + (size_t)i * 4);
			const int largest = (int)(v >> 30);
			float q[4], sum = 0;
			for (k = 3; k >= 0; k--)
				if (k != largest)
				{
					q[k] = 0.70710678f * (float)(v & 511) / 511.f;
					if (v & 512)
						q[k] = -q[k];
					sum += q[k] * q[k];
					v >>= 10;
				}
			q[largest] = sum < 1 ? sqrtf(1 - sum) : 0;
			set_rot(g->rot + (size_t)i * 4, q[3], q[0], q[1], q[2]);
		}
		else
		{
			const uint8_t *r = z->at[4] + (size_t)i * 3;
			const float x = (float)r[0] / 127.5f - 1, y = (float)r[1] / 127.5f - 1, w2 = (float)r[2] / 127.5f - 1;
			const float left = 1 - (x * x + y * y + w2 * w2);
			set_rot(g->rot + (size_t)i * 4, left > 0 ? sqrtf(left) : 0, x, y, w2);
		}
	}
	g->antialiased = z->flags & 1;
	if (coeffs)
	{
		const size_t n = (size_t)z->count * (size_t)coeffs * 3;
		g->sh = malloc(n);
		if (!g->sh)
			return GS_ERR_MEMORY;
		memcpy(g->sh, z->at[5], n);
		g->sh_coeffs = coeffs;
		g->sh_offset = -128;
		g->sh_scale = 1 / 128.f;
	}
	spz_set_axes(g, z->axes);
	return GS_OK;
}

/* Sizes of the six arrays; the total, or 0 if it cannot be. */
static uint64_t spz_sizes(const Spz *z, uint64_t n[6])
{
	const uint64_t c = z->count;
	n[0] = c * (z->version == 1 ? 6 : 9);
	n[1] = c;
	n[2] = n[3] = c * 3;
	n[4] = c * (z->version >= 3 ? 4 : 3);
	n[5] = c * (uint64_t)coeffs_of_degree(z->degree) * 3;
	return n[0] + n[1] + n[2] + n[3] + n[4] + n[5];
}

static int spz_header(const uint8_t *p, Spz *z)
{
	z->version = rd32(p + 4);
	z->count = rd32(p + 8);
	z->degree = p[12];
	z->bits = p[13];
	z->flags = p[14];
	if (z->version < 1 || z->version > 4)
		return GS_ERR_VARIANT;
	if (!z->count || z->count > 0x7fffffff || z->degree > 4 || z->bits > 30)
		return GS_ERR_DATA;
	return GS_OK;
}

static int load_spz_gzip(const uint8_t *data, size_t size, GSplats *g)
{
	uint8_t head[16], *all = NULL;
	uint64_t n[6], total;
	size_t rest;
	z_stream s;
	Spz z;
	int k, res;
	memset(&s, 0, sizeof(s));
	if (inflateInit2(&s, 16 + MAX_WBITS) != Z_OK)
		return GS_ERR_MEMORY;
	s.next_in = (Bytef *)data;
	s.avail_in = (uInt)size;
	s.next_out = head;
	s.avail_out = 16;
	res = inflate(&s, Z_SYNC_FLUSH);
	if ((res != Z_OK && res != Z_STREAM_END) || s.avail_out || rd32(head) != SPZ_MAGIC)
	{
		inflateEnd(&s);
		return GS_ERR_DATA;
	}
	memset(&z, 0, sizeof(z));
	res = spz_header(head, &z);
	total = res ? 0 : spz_sizes(&z, n);
	/* deflate does not go beyond 1032 to 1 */
	if (!res && (total > INFLATE_MAX || total / 1032 > size))
		res = GS_ERR_DATA;
	/* room for the few records that may follow */
	if (!res && !(all = malloc((size_t)total + 4096)))
		res = GS_ERR_MEMORY;
	if (!res)
	{
		s.next_out = all;
		s.avail_out = (uInt)total + 4096;
		do
			k = inflate(&s, Z_NO_FLUSH);
		while (k == Z_OK && s.avail_out);
		rest = (size_t)total + 4096 - s.avail_out;
		if (rest < total)
			res = GS_ERR_DATA;
		else
		{
			const uint8_t *at = all;
			for (k = 0; k < 6; k++)
			{
				z.at[k] = at;
				at += n[k];
			}
			if (z.flags & 2)
				z.axes = spz_axes(at, rest - (size_t)total);
			res = spz_unpack(&z, g);
		}
	}
	inflateEnd(&s);
	free(all);
	return res;
}

static int load_spz_zstd(const uint8_t *data, size_t size, GSplats *g)
{
	uint64_t n[6], total, at;
	uint8_t *all, *out;
	uint32_t toc;
	Spz z;
	int k, res, streams = 0, stream = 0;
	if (size < 32)
		return GS_ERR_DATA;
	memset(&z, 0, sizeof(z));
	res = spz_header(data, &z);
	if (res)
		return res;
	if (z.version < 4)
		return GS_ERR_DATA;
	total = spz_sizes(&z, n);
	toc = rd32(data + 16);
	for (k = 0; k < 6; k++)
		streams += n[k] != 0;
	if (data[15] != streams || toc < 32 || toc > size || size - toc < (size_t)streams * 16)
		return GS_ERR_DATA;
	/* the bound of the reference decoder: 1024 to 1 */
	if (total > INFLATE_MAX || (uint64_t)z.count * 9 > (uint64_t)size * 1024)
		return GS_ERR_DATA;
	at = (uint64_t)toc + (uint64_t)streams * 16;
	all = malloc((size_t)total);
	if (!all)
		return GS_ERR_MEMORY;
	out = all;
	for (k = 0; k < 6 && !res; k++)
	{
		uint64_t packed;
		z.at[k] = out;
		if (!n[k])
			continue;
		packed = rd64(data + toc + stream * 16);
		if (rd64(data + toc + stream * 16 + 8) != n[k] || packed > size - at)
			res = GS_ERR_DATA;
		/* the frames of extensions that may follow the last one are skipped by zstd */
		else if (ZSTD_decompress(out, (size_t)n[k], data + at, (size_t)packed) != (size_t)n[k])
			res = GS_ERR_DATA;
		at += packed;
		out += n[k];
		stream++;
	}
	if (z.flags & 2)
		z.axes = spz_axes(data + 32, toc - 32);
	if (!res)
		res = spz_unpack(&z, g);
	free(all);
	return res;
}

/* ---- .splat ------------------------------------------------------------- */

static int load_splat(const uint8_t *data, size_t size, GSplats *g)
{
	const uint32_t n = (uint32_t)(size / 32);
	uint32_t i;
	int k, res;
	if (!n || size % 32)
		return GS_ERR_DATA;
	/* no magic number: the first records must hold a size and a place */
	for (i = 0; i < n && i < 64; i++)
		for (k = 0; k < 6; k++)
		{
			const float v = rdf(data + (size_t)i * 32 + k * 4);
			if (!(fabsf(v) < 1e9f) || (k > 2 && v < 0))
				return GS_ERR_DATA;
		}
	res = alloc_splats(g, n);
	if (res)
		return res;
	for (i = 0; i < n; i++)
	{
		const uint8_t *p = data + (size_t)i * 32;
		for (k = 0; k < 3; k++)
		{
			g->pos[i * 3 + k] = rdf(p + k * 4);
			g->scale[i * 3 + k] = rdf(p + 12 + k * 4);
		}
		for (k = 0; k < 4; k++)
			g->rgba[i * 4 + k] = (float)p[24 + k] / 255.f;
		set_rot(g->rot + (size_t)i * 4, (float)p[28] - 128, (float)p[29] - 128, (float)p[30] - 128, (float)p[31] - 128);
	}
	set_axes(g, "RDF");
	return GS_OK;
}

/* ---- PLY ---------------------------------------------------------------- */

#define PLY_PROPS 128

typedef struct
{
	char name[32];
	int size;    /* bytes: 1, 2, 4 or 8 */
	int is_float;
	int at;      /* in the record */
} PlyProp;

typedef struct
{
	char name[16];
	uint32_t count;
	PlyProp props[PLY_PROPS];
	int nb, stride;
	const uint8_t *data;
} PlyElem;

static int ply_type(const char *t, int *size, int *is_float)
{
	static const struct
	{
		const char *name;
		int size, is_float;
	} types[] = {{"float", 4, 1}, {"float32", 4, 1}, {"double", 8, 1}, {"float64", 8, 1}, {"uchar", 1, 0}, {"uint8", 1, 0}, {"char", 1, 0}, {"int8", 1, 0}, {"ushort", 2, 0}, {"uint16", 2, 0}, {"short", 2, 0}, {"int16", 2, 0}, {"uint", 4, 0}, {"uint32", 4, 0}, {"int", 4, 0}, {"int32", 4, 0}};
	size_t i;
	for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
		if (!strcmp(types[i].name, t))
		{
			*size = types[i].size;
			*is_float = types[i].is_float;
			return 1;
		}
	return 0;
}

/* The words of a line, cut in place; returns their number. */
static int cut_words(char *line, char *w[5])
{
	int n = 0;
	while (n < 5)
	{
		while (*line == ' ' || *line == '\t')
			line++;
		if (!*line)
			break;
		w[n++] = line;
		while (*line && *line != ' ' && *line != '\t')
			line++;
		if (*line)
			*line++ = 0;
	}
	return n;
}

static const PlyProp *ply_find(const PlyElem *e, const char *name, int size, int is_float)
{
	int i;
	for (i = 0; e && i < e->nb; i++)
		if (!strcmp(e->props[i].name, name))
			return e->props[i].size == size && e->props[i].is_float == is_float ? &e->props[i] : NULL;
	return NULL;
}

static const PlyProp *ply_rest(const PlyElem *e, int k, int size, int is_float)
{
	char name[16] = "f_rest_";
	int n = 7;
	if (k > 9)
		name[n++] = (char)('0' + k / 10);
	name[n++] = (char)('0' + k % 10);
	name[n] = 0;
	return ply_find(e, name, size, is_float);
}

static int ply_coeffs(const PlyElem *e, int size, int is_float)
{
	static const int known[4] = {24, 15, 8, 3};
	int n = 0, i;
	while (n < GS_MAX_SH * 3 && ply_rest(e, n, size, is_float))
		n++;
	for (i = 0; i < 4; i++)
		if (n >= known[i] * 3)
			return known[i];
	return 0;
}

static int load_ply_packed(const PlyElem *v, const PlyElem *chunk, const PlyElem *sh, GSplats *g)
{
	static const char *const bound_names[18] = {
		"min_x", "min_y", "min_z", "max_x", "max_y", "max_z",
		"min_scale_x", "min_scale_y", "min_scale_z", "max_scale_x", "max_scale_y", "max_scale_z",
		"min_r", "min_g", "min_b", "max_r", "max_g", "max_b"};
	const PlyProp *pos = ply_find(v, "packed_position", 4, 0), *rot = ply_find(v, "packed_rotation", 4, 0);
	const PlyProp *scale = ply_find(v, "packed_scale", 4, 0), *color = ply_find(v, "packed_color", 4, 0);
	const PlyProp *b[18], *rest[GS_MAX_SH * 3];
	int k, c, res, has_colors, coeffs = 0;
	uint32_t i;
	if (!pos || !rot || !scale || !color || !chunk || ((uint64_t)v->count + 255) / 256 > chunk->count)
		return GS_ERR_DATA;
	for (k = 0; k < 18; k++)
		b[k] = ply_find(chunk, bound_names[k], 4, 1);
	for (k = 0; k < 12; k++)
		if (!b[k])
			return GS_ERR_DATA;
	for (has_colors = 1, k = 12; k < 18; k++)
		has_colors = has_colors && b[k];
	res = alloc_splats(g, v->count);
	if (res)
		return res;
	if (sh && sh->count >= v->count)
		coeffs = ply_coeffs(sh, 1, 0);
	if (coeffs)
	{
		for (k = 0; k < coeffs * 3; k++)
			rest[k] = ply_rest(sh, k, 1, 0);
		g->sh = malloc((size_t)v->count * (size_t)coeffs * 3);
		if (!g->sh)
			return GS_ERR_MEMORY;
		g->sh_coeffs = coeffs;
		g->sh_offset = 0.5f - 128;
		g->sh_scale = 8 / 256.f;
		g->sh_ends = 1;
	}
	for (i = 0; i < v->count; i++)
	{
		const uint8_t *r = v->data + (size_t)i * (size_t)v->stride, *cd = chunk->data + (size_t)(i >> 8) * (size_t)chunk->stride;
		const uint32_t p = rd32(r + pos->at), q = rd32(r + rot->at), s = rd32(r + scale->at), col = rd32(r + color->at);
		const float ps[3] = {(float)(p >> 21) / 2047.f, (float)(p >> 11 & 1023) / 1023.f, (float)(p & 2047) / 2047.f};
		const float ss[3] = {(float)(s >> 21) / 2047.f, (float)(s >> 11 & 1023) / 1023.f, (float)(s & 2047) / 2047.f};
		float o[3], sum = 0, w[4];
		const int largest = (int)(q >> 30);
		for (k = 0; k < 3; k++)
		{
			const float lo = rdf(cd + b[k]->at), hi = rdf(cd + b[3 + k]->at), slo = rdf(cd + b[6 + k]->at), shi = rdf(cd + b[9 + k]->at);
			float t = (float)(col >> (24 - 8 * k) & 255) / 255.f;
			g->pos[i * 3 + k] = lo * (1 - ps[k]) + hi * ps[k];
			g->scale[i * 3 + k] = (float)exp(slo * (1 - ss[k]) + shi * ss[k]);
			if (has_colors)
				t = rdf(cd + b[12 + k]->at) * (1 - t) + rdf(cd + b[15 + k]->at) * t;
			g->rgba[i * 4 + k] = t;
			o[k] = ((float)(q >> (20 - 10 * k) & 1023) / 1023.f - 0.5f) * 1.41421356f;
			sum += o[k] * o[k];
		}
		g->rgba[i * 4 + 3] = (float)(col & 255) / 255.f;
		for (k = c = 0; k < 4; k++)
			w[k] = k == largest ? (sum < 1 ? sqrtf(1 - sum) : 0) : o[c++];
		set_rot(g->rot + (size_t)i * 4, w[0], w[1], w[2], w[3]);
		for (k = 0; k < coeffs; k++)
			for (c = 0; c < 3; c++)
				g->sh[((size_t)i * (size_t)coeffs + (size_t)k) * 3 + (size_t)c] = sh->data[(size_t)i * (size_t)sh->stride + (size_t)rest[c * coeffs + k]->at];
	}
	return GS_OK;
}

static int load_ply_plain(const PlyElem *v, GSplats *g)
{
	static const char *const names[14] = {"x", "y", "z", "scale_0", "scale_1", "scale_2", "rot_0", "rot_1", "rot_2", "rot_3", "f_dc_0", "f_dc_1", "f_dc_2", "opacity"};
	const PlyProp *p[14], *rest[GS_MAX_SH * 3];
	int k, c, res, coeffs, linear = 0;
	uint32_t i;
	for (k = 0; k < 14; k++)
	{
		p[k] = ply_find(v, names[k], 4, 1);
		/* the opacity itself, that PlayCanvas's tools write where it goes beyond 1 */
		if (!p[k] && k == 13)
		{
			p[k] = ply_find(v, "opacity_linear", 4, 1);
			linear = 1;
		}
		if (!p[k])
			return GS_ERR_NOT_SPLATS;
	}
	res = alloc_splats(g, v->count);
	if (res)
		return res;
	coeffs = ply_coeffs(v, 4, 1);
	if (coeffs)
	{
		for (k = 0; k < coeffs * 3; k++)
			rest[k] = ply_rest(v, k, 4, 1);
		g->shf = malloc((size_t)v->count * (size_t)coeffs * 12);
		if (!g->shf)
			return GS_ERR_MEMORY;
		g->sh_coeffs = coeffs;
	}
	for (i = 0; i < v->count; i++)
	{
		const uint8_t *r = v->data + (size_t)i * (size_t)v->stride;
		for (k = 0; k < 3; k++)
		{
			g->pos[i * 3 + k] = rdf(r + p[k]->at);
			g->scale[i * 3 + k] = (float)exp(rdf(r + p[3 + k]->at));
			g->rgba[i * 4 + k] = rdf(r + p[10 + k]->at) * SH_C0 + 0.5f;
		}
		if (linear)
			g->rgba[i * 4 + 3] = rdf(r + p[13]->at) > 1 ? 1 : rdf(r + p[13]->at);
		else
			g->rgba[i * 4 + 3] = 1 / (1 + (float)exp(-rdf(r + p[13]->at)));
		set_rot(g->rot + (size_t)i * 4, rdf(r + p[6]->at), rdf(r + p[7]->at), rdf(r + p[8]->at), rdf(r + p[9]->at));
		/* the file has all the reds, then the greens, then the blues */
		for (k = 0; k < coeffs; k++)
			for (c = 0; c < 3; c++)
				g->shf[((size_t)i * (size_t)coeffs + (size_t)k) * 3 + (size_t)c] = rdf(r + rest[c * coeffs + k]->at);
	}
	return GS_OK;
}

static int load_ply(const uint8_t *data, size_t size, GSplats *g)
{
	PlyElem *e = calloc(4, sizeof(*e)); /* those that are read, and one for the others */
	const PlyElem *v = NULL, *chunk = NULL, *sh = NULL;
	int nb = 0, k, res = GS_ERR_DATA, binary = 0, ended = 0;
	size_t at = 0;
	if (!e)
		return GS_ERR_MEMORY;
	while (at < size && !ended)
	{
		char line[128], *w[5];
		size_t n = 0;
		int words;
		while (at < size && data[at] != '\n')
		{
			if (n < sizeof(line) - 1)
				line[n++] = (char)data[at];
			at++;
		}
		if (at == size)
			goto done;
		at++;
		if (n && line[n - 1] == '\r')
			n--;
		line[n] = 0;
		words = cut_words(line, w);
		if (!words || !strcmp(w[0], "comment") || !strcmp(w[0], "obj_info") || !strcmp(w[0], "ply"))
			continue;
		if (!strcmp(w[0], "end_header"))
			ended = 1;
		else if (!strcmp(w[0], "format") && words > 1)
			binary = !strcmp(w[1], "binary_little_endian");
		else if (!strcmp(w[0], "element") && words > 2)
		{
			uint64_t c = 0;
			const char *digit = w[2];
			while (*digit >= '0' && *digit <= '9' && c <= 0x7fffffff)
				c = c * 10 + (uint64_t)(*digit++ - '0');
			if (nb == 4)
			{
				/* what follows the splats does not matter here */
				if (v)
					break;
				goto done;
			}
			if (c > 0x7fffffff || strlen(w[1]) >= sizeof(e->name))
				goto done;
			strcpy(e[nb].name, w[1]);
			e[nb++].count = (uint32_t)c;
			if (!strcmp(w[1], "vertex"))
				v = &e[nb - 1];
			else if (!strcmp(w[1], "chunk"))
				chunk = &e[nb - 1];
			else if (!strcmp(w[1], "sh"))
				sh = &e[nb - 1];
		}
		else if (!strcmp(w[0], "property") && words > 2 && nb)
		{
			PlyElem *t = &e[nb - 1];
			PlyProp *p;
			if (!strcmp(w[1], "list"))
			{
				/* faces: a mesh, unless the splats come before */
				res = GS_ERR_NOT_SPLATS;
				goto done;
			}
			if (t->nb == PLY_PROPS || strlen(w[2]) >= sizeof(p->name))
			{
				res = GS_ERR_VARIANT;
				goto done;
			}
			p = &t->props[t->nb];
			if (!ply_type(w[1], &p->size, &p->is_float))
				goto done;
			strcpy(p->name, w[2]);
			p->at = t->stride;
			t->stride += p->size;
			t->nb++;
		}
	}
	if (!ended || !v || !v->count)
		goto done;
	if (!binary)
	{
		res = ply_find(v, "f_dc_0", 4, 1) ? GS_ERR_VARIANT : GS_ERR_NOT_SPLATS;
		goto done;
	}
	for (k = 0; k < nb; k++)
	{
		const uint64_t n = (uint64_t)e[k].count * (uint64_t)e[k].stride;
		e[k].data = data + at;
		if (n > size - at)
		{
			if (&e[k] == v || &e[k] == chunk || &e[k] == sh || !v->data)
				goto done;
			break;
		}
		at += (size_t)n;
	}
	res = ply_find(v, "packed_position", 4, 0) ? load_ply_packed(v, chunk, sh, g) : load_ply_plain(v, g);
	set_axes(g, "RDF");
done:
	free(e);
	return res;
}

/* ------------------------------------------------------------------------- */

int gs_load(const uint8_t *data, size_t size, GSplats *g)
{
	int res;
	memset(g, 0, sizeof(*g));
	if (size < 32)
		return GS_ERR_DATA;
	if (rd32(data) == SPZ_MAGIC)
		res = load_spz_zstd(data, size, g);
	else if (data[0] == 0x1f && data[1] == 0x8b)
		res = load_spz_gzip(data, size, g);
	else if (!memcmp(data, "ply\n", 4) || !memcmp(data, "ply\r\n", 5))
		res = load_ply(data, size, g);
	else
		res = load_splat(data, size, g);
	if (res)
		gs_free(g);
	return res;
}

static int holds(const uint8_t *data, size_t size, const char *word)
{
	const size_t n = strlen(word);
	size_t i;
	for (i = 0; i + n <= size; i++)
		if (data[i] == (uint8_t)word[0] && !memcmp(data + i, word, n))
			return 1;
	return 0;
}

int gs_probe(const uint8_t *data, size_t size)
{
	if (size < 32)
		return 0;
	if (rd32(data) == SPZ_MAGIC)
		return 1;
	if (data[0] == 0x1f && data[1] == 0x8b)
	{
		uint8_t head[4] = {0};
		z_stream s;
		int res;
		memset(&s, 0, sizeof(s));
		if (inflateInit2(&s, 16 + MAX_WBITS) != Z_OK)
			return 0;
		s.next_in = (Bytef *)data;
		s.avail_in = (uInt)size;
		s.next_out = head;
		s.avail_out = 4;
		res = inflate(&s, Z_SYNC_FLUSH);
		inflateEnd(&s);
		return (res == Z_OK || res == Z_STREAM_END) && rd32(head) == SPZ_MAGIC;
	}
	if (memcmp(data, "ply\n", 4) && memcmp(data, "ply\r\n", 5))
		return 0;
	/* the header only: the numbers after it may be anything */
	if (size > 8192)
		size = 8192;
	return holds(data, size, " packed_position") || holds(data, size, " f_dc_0");
}
