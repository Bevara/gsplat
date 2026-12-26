/*
 *  3D Gaussian splats: the files (SPZ, .splat, PLY) and a software renderer.
 *  No GPAC here, so that these files also build natively, to be compared with
 *  other tools.
 */
#ifndef GSPLAT_H
#define GSPLAT_H

#include <stddef.h>
#include <stdint.h>

enum
{
	GS_OK = 0,
	GS_ERR_DATA = -1,    /* truncated or malformed */
	GS_ERR_VARIANT = -2, /* a variant that is not read */
	GS_ERR_MEMORY = -3,
	GS_ERR_NOT_SPLATS = -4 /* a PLY that holds something else: a mesh, a cloud of points */
};

/* 24 coefficients: spherical harmonics up to degree 4, the constant left out. */
#define GS_MAX_SH 24

typedef struct
{
	uint32_t count;
	float *pos;      /* 3 by splat */
	float *rot;      /* 4 by splat: w, x, y, z, of length 1 */
	float *scale;    /* 3 by splat: standard deviations, not their logarithm */
	float *rgba;     /* 4 by splat: colour (0..1, may go beyond) and opacity (0..1) */
	int sh_coeffs;   /* 0, 3, 8, 15 or 24 */
	uint8_t *sh;     /* sh_coeffs * 3 by splat, as red, green, blue of each coefficient */
	float *shf;      /* the same, for the files that keep them as numbers: one of the two */
	float sh_scale, sh_offset; /* value = (byte + sh_offset) * sh_scale; 0 and 255 are clamped if sh_ends */
	int sh_ends;
	int antialiased; /* trained for the filter of Mip-Splatting */
	float up[3];     /* the axes of the file, seen by whoever made it */
	float front[3];  /* from the scene to the viewer */
	float right[3];  /* to the right of the viewer: some axes are left-handed */
} GSplats;

/* Reads a whole file. On success, gs_free() is needed. */
int gs_load(const uint8_t *data, size_t size, GSplats *g);
void gs_free(GSplats *g);
/* 1 if these first bytes are those of an SPZ file, or of a PLY that holds splats. */
int gs_probe(const uint8_t *data, size_t size);
float gs_sh(const GSplats *g, uint32_t splat, int coeff, int channel);

typedef struct
{
	double eye[3], target[3], up[3];
	double fov; /* vertical, in degrees */
	double near_z;
	int mirror; /* the axes are left-handed */
} GSCamera;

/* The point of view: on the bulk of the splats, that a capture surrounds with a
 * few very far ones, from the front, to the right and above. */
int gs_frame(const GSplats *g, GSCamera *cam);

/* Draws the splats on black, in 24-bit RGB. */
int gs_render(const GSplats *g, const GSCamera *cam, int width, int height, uint8_t *rgb);

#endif
