/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / Gaussian splat filter: 3D captures in SPZ,
 *  .splat and PLY, drawn as one picture.
 *
 *  The readers (splat_load.c) and the renderer (splat_render.c) have no GPAC
 *  dependency, see gsplat.h.
 *
 *  A PLY of splats has the same name as a PLY of triangles, that another
 *  filter draws: it is recognised by its header, and the extension "ply" is
 *  not claimed.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>

#include "gsplat.h"

#define PIC_WIDTH 1024
#define PIC_HEIGHT 768

typedef struct
{
	GF_FilterPid *ipid, *opid;
} GF_GSplatDecCtx;

static GF_Err gsplatdec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	GF_GSplatDecCtx *ctx = (GF_GSplatDecCtx *)gf_filter_get_udta(filter);

	if (is_remove)
	{
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);

	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_VISUAL));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(GF_PIXEL_RGB));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_WIDTH, &PROP_UINT(PIC_WIDTH));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_HEIGHT, &PROP_UINT(PIC_HEIGHT));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE, &PROP_UINT(PIC_WIDTH * 3));
	return GF_OK;
}

static GF_Err gsplatdec_process(GF_Filter *filter)
{
	GF_GSplatDecCtx *ctx = (GF_GSplatDecCtx *)gf_filter_get_udta(filter);
	GF_FilterPacket *pck, *dst_pck;
	GSplats splats;
	GSCamera cam;
	const u8 *data;
	u8 *output;
	u32 size;
	int res;

	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = gf_filter_pck_get_data(pck, &size);
	if (!data)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_IO_ERR;
	}
	res = gs_load(data, size, &splats);
	gf_filter_pid_drop_packet(ctx->ipid);
	if (res == GS_OK)
	{
		res = gs_frame(&splats, &cam);
		if (res == GS_OK)
		{
			dst_pck = gf_filter_pck_new_alloc(ctx->opid, PIC_WIDTH * PIC_HEIGHT * 3, &output);
			res = dst_pck ? gs_render(&splats, &cam, PIC_WIDTH, PIC_HEIGHT, output) : GS_ERR_MEMORY;
			if (res == GS_OK)
			{
				gf_filter_pck_set_cts(dst_pck, 0);
				gf_filter_pck_set_sap(dst_pck, GF_FILTER_SAP_1);
				gf_filter_pck_send(dst_pck);
			}
			else if (dst_pck)
				gf_filter_pck_discard(dst_pck);
		}
		gs_free(&splats);
	}

	switch (res)
	{
	case GS_OK:
		gf_filter_pid_set_eos(ctx->opid);
		return GF_EOS;
	case GS_ERR_MEMORY:
		return GF_OUT_OF_MEM;
	case GS_ERR_NOT_SPLATS:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[GSplatDec] This PLY holds no Gaussian splats\n"));
		return GF_NOT_SUPPORTED;
	case GS_ERR_VARIANT:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[GSplatDec] Unsupported variant of this format\n"));
		return GF_NOT_SUPPORTED;
	default:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[GSplatDec] Truncated or malformed file\n"));
		return GF_NON_COMPLIANT_BITSTREAM;
	}
}

static const char *gsplatdec_probe_data(const u8 *data, u32 size, GF_FilterProbeScore *score)
{
	if (gs_probe(data, size))
	{
		*score = GF_FPROBE_SUPPORTED;
		return "model/x-gaussian-splat";
	}
	*score = GF_FPROBE_NOT_SUPPORTED;
	return NULL;
}

static const GF_FilterCapability GSplatDecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, "spz|splat"),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_MIME, "model/x-gaussian-splat|model/spz|application/x-spz"),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister GSplatDecoderRegister = {
	.name = "gsplatdec",
	GF_FS_SET_DESCRIPTION("3D Gaussian splat viewer (SPZ, .splat, PLY)")
		GF_FS_SET_HELP("This filter draws 3D Gaussian splats, the captures of real places and objects, as a picture of 1024 x 768 pixels: SPZ of versions 1 to 4, .splat, and PLY, as the original code writes it or packed by PlayCanvas. The point of view is fixed: on the bulk of the splats, from the front, to the right and above.")
			.private_size = sizeof(GF_GSplatDecCtx),
	SETCAPS(GSplatDecCaps),
	.configure_pid = gsplatdec_configure_pid,
	.process = gsplatdec_process,
	.probe_data = gsplatdec_probe_data,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE gsplatdec_register(GF_FilterSession *session)
{
	return &GSplatDecoderRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_gsplatdec(void) {
    gf_filter_auto_register("gsplatdec", gsplatdec_register);
}
