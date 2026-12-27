/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/mux.h"
#include "core/os.h"

#include <libavformat/avformat.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

int cb_mux_write(const char *path, const char *container, const cb_mux_stream *streams,
                 int n_streams, const cb_snapshot *snap)
{
    char tmp[1024];
    if (snprintf(tmp, sizeof tmp, "%s.part", path) >= (int)sizeof tmp)
        return AVERROR(ENAMETOOLONG);

    bool mp4 = !strcmp(container, "mp4");
    AVFormatContext *f = NULL;
    AVPacket *pkt = NULL;
    AVDictionary *opts = NULL;
    int r = avformat_alloc_output_context2(&f, NULL, mp4 ? "mp4" : "matroska", tmp);
    if (r < 0)
        return r;

    for (int i = 0; i < n_streams; i++) {
        const AVCodecContext *enc = streams[i].enc;
        AVStream *st = avformat_new_stream(f, NULL);
        if (!st) {
            r = AVERROR(ENOMEM);
            goto done;
        }
        if ((r = avcodec_parameters_from_context(st->codecpar, enc)) < 0)
            goto done;
        /* The encoder's start-up padding is long gone from the buffer. */
        st->codecpar->initial_padding = 0;
        st->codecpar->codec_tag = mp4 && enc->codec_id == AV_CODEC_ID_HEVC
                                ? MKTAG('h', 'v', 'c', '1') : 0;
        st->time_base = enc->time_base;
        if (enc->codec_type == AVMEDIA_TYPE_VIDEO)
            st->avg_frame_rate = st->r_frame_rate = enc->framerate;
        if (i <= 1) /* players start with the video and the first audio track */
            st->disposition |= AV_DISPOSITION_DEFAULT;
        av_dict_set(&st->metadata, "title", streams[i].title, 0);
        if (mp4)
            av_dict_set(&st->metadata, "handler_name", streams[i].title, 0);
    }

    if ((r = avio_open(&f->pb, tmp, AVIO_FLAG_WRITE)) < 0)
        goto done;
    if (mp4)
        av_dict_set(&opts, "movflags", "+faststart", 0);
    if ((r = avformat_write_header(f, &opts)) < 0)
        goto done;
    if (!(pkt = av_packet_alloc())) {
        r = AVERROR(ENOMEM);
        goto done;
    }
    for (int i = 0; i < snap->n; i++) {
        if ((r = av_packet_ref(pkt, snap->pkts[i])) < 0)
            goto done;
        AVStream *st = f->streams[pkt->stream_index];
        int64_t off = av_rescale_q(snap->start, snap->start_tb, pkt->time_base);
        pkt->pts -= off;
        pkt->dts -= off;
        av_packet_rescale_ts(pkt, pkt->time_base, st->time_base);
        pkt->time_base = st->time_base;
        if ((r = av_interleaved_write_frame(f, pkt)) < 0)
            goto done;
    }
    r = av_write_trailer(f);
done:
    av_dict_free(&opts);
    av_packet_free(&pkt);
    if (f->pb) {
        int c = avio_closep(&f->pb);
        if (r >= 0)
            r = c;
        int e = r >= 0 ? cb_replace_file(tmp, path) : 0;
        if (e < 0)
            r = AVERROR(-e);
        if (r < 0)
            remove(tmp);
    }
    avformat_free_context(f);
    return r < 0 ? r : 0;
}
