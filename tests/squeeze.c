/* SPDX-License-Identifier: GPL-3.0-or-later */
/* squeeze FROM TO CODEC QUALITY EFFORT MB: saves the video of a recording again, exactly
 * as "Efficient" would have. For stress.sh; not a test by itself. */
#include "core/compress.h"
#include "core/os.h"

#include <libavformat/avformat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 7)
        return fprintf(stderr, "squeeze FROM TO CODEC QUALITY EFFORT MB\n"), 2;
    AVFormatContext *in = NULL;
    AVCodecContext *x = avcodec_alloc_context3(NULL);
    AVPacket *p = av_packet_alloc();
    cb_ring *ring = cb_ring_new(3600 * 1000000LL, (size_t)8 << 30);
    cb_snapshot s = { 0 };
    char err[256] = "cannot read it";
    cb_log_level = getenv("VERBOSE") ? CB_DEBUG : CB_WARN;
    av_log_set_level(AV_LOG_ERROR);
    int r = avformat_open_input(&in, argv[1], NULL, NULL);
    if (r >= 0)
        r = avformat_find_stream_info(in, NULL);
    int v = r < 0 ? r : av_find_best_stream(in, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (v < 0 || !x || !p || !ring)
        return fprintf(stderr, "%s: %s\n", argv[1], err), 1;
    AVStream *st = in->streams[v];
    r = avcodec_parameters_to_context(x, st->codecpar);
    x->framerate = av_guess_frame_rate(in, st, NULL);
    x->time_base = av_inv_q(x->framerate);
    while (r >= 0 && av_read_frame(in, p) >= 0)
    {
        if (p->stream_index == v)
        {
            av_packet_rescale_ts(p, st->time_base, x->time_base);
            p->time_base = x->time_base;
            p->duration = 1;
            p->stream_index = 0;
            r = cb_ring_push(ring, p);
        }
        av_packet_unref(p);
    }
    if (r >= 0)
        r = cb_ring_snapshot(ring, 3600 * 1000000LL, CB_RING_ALL, &s);
    cb_mux_stream out = { x, "video" };
    cb_compress_opts o = { argv[3], argv[4], argv[5], 0, (int64_t)(atof(argv[6]) * 1e6) };
    cb_thread_background(getenv("HURRY") != NULL);
    int64_t t = cb_now_ns();
    if (r >= 0)
        r = cb_compress(&s, &out, 1, &o, NULL, err, sizeof err);
    double secs = (cb_now_ns() - t) / 1e9;
    if (r >= 0)
        r = cb_mux_write(argv[2], "mp4", &out, 1, &s);
    if (r < 0)
        return fprintf(stderr, "%s: %s\n", argv[1], err), 1;
    printf("%.1f %.1f\n", cb_snapshot_size(&s) / 1e6, secs);
    if (out.enc != x)
        avcodec_free_context((AVCodecContext **)&out.enc);
    cb_snapshot_free(&s);
    cb_ring_free(&ring);
    av_packet_free(&p);
    avcodec_free_context(&x);
    avformat_close_input(&in);
    return 0;
}
