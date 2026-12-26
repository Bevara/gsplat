/*
 *  Draws 3D Gaussian splats in software, as in "3D Gaussian Splatting for
 *  Real-Time Radiance Field Rendering" (Kerbl et al., 2023): each splat is
 *  projected to an ellipse, and the ellipses are blended from the nearest to
 *  the farthest.
 */
#include "gsplat.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TILE 16
/* The light that still goes through: below this, a tile takes nothing more. */
#define DARK (1.f / 1024.f)

static double dot3(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void cross3(const double *a, const double *b, double *o)
{
	const double x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
	o[0] = x;
	o[1] = y;
	o[2] = z;
}
static double norm3(double *a)
{
	const double n = sqrt(dot3(a, a));
	if (n > 0)
	{
		a[0] /= n;
		a[1] /= n;
		a[2] /= n;
	}
	return n;
}

static int cmp_float(const void *a, const void *b)
{
	const float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : x > y;
}

static int usable(const GSplats *g, uint32_t i)
{
	int k;
	for (k = 0; k < 3; k++)
		if (!(fabsf(g->pos[i * 3 + k]) < 1e9f) || !(g->scale[i * 3 + k] < 1e9f))
			return 0;
	for (k = 0; k < 3; k++)
		if (!(fabsf(g->rgba[i * 4 + k]) < 1e6f))
			return 0;
	return g->rgba[i * 4 + 3] >= 1 / 255.f;
}

int gs_frame(const GSplats *g, GSCamera *cam)
{
	/* one splat out of n is enough for a median */
	const uint32_t step = g->count / 100000 + 1, room = g->count / step + 1;
	float *v = malloc((size_t)room * 4);
	double up[3], front[3], right[3], radius, dir[3];
	uint32_t i, n;
	int k;
	if (!v)
		return GS_ERR_MEMORY;
	for (k = 0; k < 3; k++)
	{
		for (n = 0, i = 0; i < g->count; i += step)
			if (usable(g, i) && g->rgba[i * 4 + 3] > 0.1f)
				v[n++] = g->pos[i * 3 + k];
		if (!n)
		{
			free(v);
			return GS_ERR_DATA;
		}
		qsort(v, n, 4, cmp_float);
		cam->target[k] = v[n / 2];
		up[k] = g->up[k];
		front[k] = g->front[k];
		right[k] = g->right[k];
	}
	for (n = 0, i = 0; i < g->count; i += step)
		if (usable(g, i) && g->rgba[i * 4 + 3] > 0.1f)
		{
			double d = 0;
			for (k = 0; k < 3; k++)
				d += (g->pos[i * 3 + k] - cam->target[k]) * (g->pos[i * 3 + k] - cam->target[k]);
			v[n++] = (float)sqrt(d);
		}
	qsort(v, n, 4, cmp_float);
	radius = v[n / 2];
	free(v);
	if (radius < 1e-6)
		radius = 3 * (double)(g->scale[0] > 1e-6f ? g->scale[0] : 1e-6f);
	for (k = 0; k < 3; k++)
		dir[k] = front[k] + 0.45 * right[k] + 0.42 * up[k];
	norm3(dir);
	for (k = 0; k < 3; k++)
	{
		cam->eye[k] = cam->target[k] + 3 * radius * dir[k];
		cam->up[k] = up[k];
	}
	cross3(up, front, dir);
	cam->mirror = dot3(dir, right) < 0;
	cam->fov = 45;
	cam->near_z = 0.3 * radius < 0.2 ? 0.3 * radius : 0.2;
	return GS_OK;
}

/* What the colour gains with the direction it is seen from. */
static void add_harmonics(const GSplats *g, uint32_t i, const double *eye, float *rgb)
{
	double d[3], b[GS_MAX_SH], x, y, z, xx, yy, zz;
	int k, c;
	for (k = 0; k < 3; k++)
		d[k] = g->pos[i * 3 + k] - eye[k];
	norm3(d);
	x = d[0];
	y = d[1];
	z = d[2];
	xx = x * x;
	yy = y * y;
	zz = z * z;
	b[0] = -0.4886025119029199 * y;
	b[1] = 0.4886025119029199 * z;
	b[2] = -0.4886025119029199 * x;
	if (g->sh_coeffs > 3)
	{
		b[3] = 1.0925484305920792 * x * y;
		b[4] = -1.0925484305920792 * y * z;
		b[5] = 0.31539156525252005 * (2 * zz - xx - yy);
		b[6] = -1.0925484305920792 * x * z;
		b[7] = 0.5462742152960396 * (xx - yy);
	}
	if (g->sh_coeffs > 8)
	{
		b[8] = -0.5900435899266435 * y * (3 * xx - yy);
		b[9] = 2.890611442640554 * x * y * z;
		b[10] = -0.4570457994644658 * y * (4 * zz - xx - yy);
		b[11] = 0.3731763325901154 * z * (2 * zz - 3 * xx - 3 * yy);
		b[12] = -0.4570457994644658 * x * (4 * zz - xx - yy);
		b[13] = 1.445305721320277 * z * (xx - yy);
		b[14] = -0.5900435899266435 * x * (xx - 3 * yy);
	}
	if (g->sh_coeffs > 15)
	{
		b[15] = 2.5033429417967046 * x * y * (xx - yy);
		b[16] = -1.7701307697799304 * y * z * (3 * xx - yy);
		b[17] = 0.9461746957575601 * x * y * (7 * zz - 1);
		b[18] = -0.6690465435572892 * y * z * (7 * zz - 3);
		b[19] = 0.10578554691520431 * (zz * (35 * zz - 30) + 3);
		b[20] = -0.6690465435572892 * x * z * (7 * zz - 3);
		b[21] = 0.47308734787878004 * (xx - yy) * (7 * zz - 1);
		b[22] = -1.7701307697799304 * x * z * (xx - 3 * yy);
		b[23] = 0.6258357354491761 * (xx * (xx - 3 * yy) - yy * (3 * xx - yy));
	}
	for (c = 0; c < 3; c++)
	{
		double s = 0;
		for (k = 0; k < g->sh_coeffs; k++)
			s += b[k] * gs_sh(g, i, k, c);
		rgb[c] += (float)s;
	}
}

/* Radix sort of the splats by depth, the nearest first. */
static int sort_depths(uint32_t *order, uint32_t *key, uint32_t n)
{
	uint32_t *o2 = malloc((size_t)n * 4 + 4), *k2 = malloc((size_t)n * 4 + 4), *t;
	uint32_t *o = order, *k = key, i;
	int pass;
	if (!o2 || !k2)
	{
		free(o2);
		free(k2);
		return 0;
	}
	/* four passes: the result comes back where it was */
	for (pass = 0; pass < 4; pass++)
	{
		uint32_t at[256] = {0}, sum = 0;
		const int s = pass * 8;
		uint32_t *on = o == order ? o2 : order, *kn = k == key ? k2 : key;
		for (i = 0; i < n; i++)
			at[k[i] >> s & 255]++;
		for (i = 0; i < 256; i++)
		{
			const uint32_t c = at[i];
			at[i] = sum;
			sum += c;
		}
		for (i = 0; i < n; i++)
		{
			const uint32_t d = at[k[i] >> s & 255]++;
			on[d] = o[i];
			kn[d] = k[i];
		}
		t = on;
		o = t;
		t = kn;
		k = t;
	}
	free(o2);
	free(k2);
	return 1;
}

typedef struct
{
	int w, h, tw, th;
	float *px;      /* red, green, blue, light left, by pixel */
	uint8_t *full;  /* by tile */
	uint8_t *dirty; /* by tile: to be looked at again */
} Canvas;

/* One ellipse: exp(-(a dx2 + 2 b dx dy + c dy2) / 2), down to 3 deviations. */
static void draw_ellipse(Canvas *cv, double cx, double cy, double vx, double vxy, double vy, double alpha, const float *rgb)
{
	const double det = vx * vy - vxy * vxy, a = vy / det, b = -vxy / det, c = vx / det;
	const double floor_v = 0.011108996538242306; /* exp(-9 / 2), so that the edge fades to nothing */
	const double ry = 3 * sqrt(vy), q = exp(-a);
	int y, y0 = (int)ceil(cy - ry - 0.5), y1 = (int)floor(cy + ry - 0.5);
	if (y0 < 0)
		y0 = 0;
	if (y1 > cv->h - 1)
		y1 = cv->h - 1;
	for (y = y0; y <= y1; y++)
	{
		const double dy = y + 0.5 - cy, m = -b * dy / a, e = m * m - (c * dy * dy - 9) / a;
		double half, xa, xb;
		int x, x0, x1;
		if (e <= 0)
			continue;
		half = sqrt(e);
		xa = cx + m - half - 0.5;
		xb = cx + m + half - 0.5;
		if (xb < 0 || xa > cv->w - 1)
			continue;
		x0 = xa < 0 ? 0 : (int)ceil(xa);
		x1 = xb > cv->w - 1 ? cv->w - 1 : (int)floor(xb);
		for (x = x0; x <= x1;)
		{
			const int t = (y / TILE) * cv->tw + x / TILE, end = (x / TILE + 1) * TILE - 1, last = end < x1 ? end : x1;
			if (!cv->full[t])
			{
				/* the exponential goes from a pixel to the next by two products */
				const double dx = x + 0.5 - cx;
				double v = exp(-0.5 * (a * dx * dx + 2 * b * dx * dy + c * dy * dy));
				double r = exp(-(a * (dx + 0.5) + b * dy));
				float *p = cv->px + ((size_t)y * (size_t)cv->w + (size_t)x) * 4;
				for (; x <= last; x++, p += 4)
				{
					double o = alpha * (v - floor_v);
					if (o > 0)
					{
						float k;
						if (o > 0.99)
							o = 0.99;
						k = (float)o * p[3];
						p[0] += rgb[0] * k;
						p[1] += rgb[1] * k;
						p[2] += rgb[2] * k;
						p[3] -= k;
					}
					v *= r;
					r *= q;
				}
				cv->dirty[t] = 1;
			}
			x = last + 1;
		}
	}
}

/* Closes the tiles that no light goes through any more; returns how many are left. */
static int close_tiles(Canvas *cv)
{
	int t, left = 0;
	for (t = 0; t < cv->tw * cv->th; t++)
	{
		const int x0 = t % cv->tw * TILE, y0 = t / cv->tw * TILE;
		int x, y, open = 0;
		if (cv->full[t])
			continue;
		if (cv->dirty[t])
		{
			for (y = y0; y < y0 + TILE && y < cv->h && !open; y++)
				for (x = x0; x < x0 + TILE && x < cv->w; x++)
					if (cv->px[((size_t)y * (size_t)cv->w + (size_t)x) * 4 + 3] > DARK)
					{
						open = 1;
						break;
					}
			cv->dirty[t] = 0;
			if (!open)
			{
				cv->full[t] = 1;
				continue;
			}
		}
		left++;
	}
	return left;
}

int gs_render(const GSplats *g, const GSCamera *cam, int width, int height, uint8_t *rgb)
{
	double fw[3], rt[3], dn[3];
	const double f = height / 2.0 / tan(cam->fov * 3.14159265358979323846 / 360), limit_x = 1.3 * width / 2.0 / f, limit_y = 1.3 * height / 2.0 / f;
	const double filter = g->antialiased ? 0.1 : 0.3;
	uint32_t *order = malloc((size_t)g->count * 4 + 4), *key = malloc((size_t)g->count * 4 + 4), i, n = 0;
	Canvas cv;
	int k, res = GS_ERR_MEMORY;
	size_t p;

	cv.w = width;
	cv.h = height;
	cv.tw = (width + TILE - 1) / TILE;
	cv.th = (height + TILE - 1) / TILE;
	cv.px = malloc((size_t)width * (size_t)height * 16);
	cv.full = calloc((size_t)cv.tw * (size_t)cv.th, 1);
	cv.dirty = calloc((size_t)cv.tw * (size_t)cv.th, 1);
	if (!order || !key || !cv.px || !cv.full || !cv.dirty)
		goto done;
	for (p = 0; p < (size_t)width * (size_t)height; p++)
	{
		cv.px[p * 4] = cv.px[p * 4 + 1] = cv.px[p * 4 + 2] = 0;
		cv.px[p * 4 + 3] = 1;
	}
	for (k = 0; k < 3; k++)
		fw[k] = cam->target[k] - cam->eye[k];
	norm3(fw);
	cross3(fw, cam->up, rt);
	norm3(rt);
	cross3(fw, rt, dn);
	if (cam->mirror)
		for (k = 0; k < 3; k++)
			rt[k] = -rt[k];

	for (i = 0; i < g->count; i++)
	{
		double z = 0;
		float zf;
		if (!usable(g, i))
			continue;
		for (k = 0; k < 3; k++)
			z += (g->pos[i * 3 + k] - cam->eye[k]) * fw[k];
		if (!(z > cam->near_z))
			continue;
		/* the bits of a positive float sort as an integer */
		zf = (float)z;
		memcpy(&key[n], &zf, 4);
		order[n++] = i;
	}
	if (!sort_depths(order, key, n))
		goto done;

	for (p = 0; p < n; p++)
	{
		const float *pos, *q, *s;
		double d[3], x, y, z, jx, jy, vx = 0, vy = 0, vxy = 0, alpha, m[3][3], cx, cy, ex, ey;
		float col[3];
		/* now and then, and more and more as the picture fills up */
		if (p && !(p & 4095) && !close_tiles(&cv))
			break;
		i = order[p];
		pos = g->pos + (size_t)i * 3;
		q = g->rot + (size_t)i * 4;
		s = g->scale + (size_t)i * 3;
		for (k = 0; k < 3; k++)
			d[k] = pos[k] - cam->eye[k];
		x = dot3(d, rt);
		y = dot3(d, dn);
		z = dot3(d, fw);
		cx = width / 2.0 + f * x / z;
		cy = height / 2.0 + f * y / z;
		/* at the side of the picture, the projection of a large splat would run
		 * away: its slope stops a little beyond the edge */
		jx = x / z;
		jy = y / z;
		jx = jx > limit_x ? limit_x : jx < -limit_x ? -limit_x : jx;
		jy = jy > limit_y ? limit_y : jy < -limit_y ? -limit_y : jy;

		m[0][0] = 1 - 2 * ((double)q[2] * q[2] + (double)q[3] * q[3]);
		m[0][1] = 2 * ((double)q[1] * q[2] - (double)q[0] * q[3]);
		m[0][2] = 2 * ((double)q[1] * q[3] + (double)q[0] * q[2]);
		m[1][0] = 2 * ((double)q[1] * q[2] + (double)q[0] * q[3]);
		m[1][1] = 1 - 2 * ((double)q[1] * q[1] + (double)q[3] * q[3]);
		m[1][2] = 2 * ((double)q[2] * q[3] - (double)q[0] * q[1]);
		m[2][0] = 2 * ((double)q[1] * q[3] - (double)q[0] * q[2]);
		m[2][1] = 2 * ((double)q[2] * q[3] + (double)q[0] * q[1]);
		m[2][2] = 1 - 2 * ((double)q[1] * q[1] + (double)q[2] * q[2]);
		/* the three axes of the splat, on the picture */
		for (k = 0; k < 3; k++)
		{
			const double ax[3] = {m[0][k], m[1][k], m[2][k]};
			const double az = dot3(ax, fw), u = f / z * s[k] * (dot3(ax, rt) - jx * az), w = f / z * s[k] * (dot3(ax, dn) - jy * az);
			vx += u * u;
			vy += w * w;
			vxy += u * w;
		}
		alpha = g->rgba[i * 4 + 3];
		if (g->antialiased)
		{
			const double was = vx * vy - vxy * vxy, now = (vx + filter) * (vy + filter) - vxy * vxy;
			alpha *= was > 0 ? sqrt(was / now) : 0;
		}
		vx += filter;
		vy += filter;
		ex = 3 * sqrt(vx);
		ey = 3 * sqrt(vy);
		if (!(ex < 1e7) || !(ey < 1e7) || cx + ex < 0 || cy + ey < 0 || cx - ex > width || cy - ey > height)
			continue;
		/* a needle seen from its side: the rounding must not turn it inside out */
		if (!(vx * vy - vxy * vxy > 0.05 * filter * filter))
			continue;
		for (k = 0; k < 3; k++)
			col[k] = g->rgba[i * 4 + k];
		if (g->sh_coeffs)
			add_harmonics(g, i, cam->eye, col);
		for (k = 0; k < 3; k++)
			if (!(col[k] > 0))
				col[k] = 0;
		draw_ellipse(&cv, cx, cy, vx, vxy, vy, alpha, col);
	}
	for (p = 0; p < (size_t)width * (size_t)height; p++)
		for (k = 0; k < 3; k++)
		{
			const float v = cv.px[p * 4 + (size_t)k] * 255.f + 0.5f;
			rgb[p * 3 + (size_t)k] = v >= 255 ? 255 : v > 0 ? (uint8_t)v : 0;
		}
	res = GS_OK;
done:
	free(order);
	free(key);
	free(cv.px);
	free(cv.full);
	free(cv.dirty);
	return res;
}
