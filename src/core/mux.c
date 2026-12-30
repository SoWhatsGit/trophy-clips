/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/mux.h"
#include "core/os.h"

#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* A clip's sound starts and ends within a packet, and what a decoder makes of
 * the first ones is not right yet: AAC blends each packet with the one before,
 * Opus takes 80 ms or more. So take a little more, starting before time 0, and have the
 * container tell players to skip that. */
static int preroll(const AVCodecContext *enc)
{
    return enc->codec_id == AV_CODEC_ID_AAC ? 1024 : enc->codec_id == AV_CODEC_ID_OPUS ? 5760
                                                                                       : 0;
}

/* Whether a packet is any use to the clip. */
static bool wanted(const cb_snapshot *s, const AVPacket *p, const AVCodecContext *enc)
{
    return enc->codec_type != AVMEDIA_TYPE_AUDIO ||
           p->pts + p->duration > av_rescale_q(s->start, s->start_tb, p->time_base) - preroll(enc);
}

/* How many samples of a track lie before the clip's start. */
static int before_start(const cb_snapshot *s, int stream, const AVCodecContext *enc)
{
    int64_t most = 0;
    for (int i = 0; i < s->n; i++)
    {
        const AVPacket *p = s->pkts[i];
        if (p->stream_index == stream && wanted(s, p, enc))
            most = FFMAX(most, av_rescale_q(s->start, s->start_tb, p->time_base) - p->pts);
    }
    return (int)most;
}

/* The last n samples of a packet are not to be played. */
static void cut_end(AVPacket *p, int n)
{
    uint8_t *d = av_packet_new_side_data(p, AV_PKT_DATA_SKIP_SAMPLES, 10);
    if (d)
    { /* as FFmpeg defines it: from the start, from the end, two reasons */
        memset(d, 0, 10);
        AV_WL32(d + 4, n);
    }
    p->duration -= n;
}

/* Some AMD cards encode AV1 only in blocks of 64x16, and 1080p with 1082 lines. The file says how large the frames really are,
 * and how much of them to leave out at the bottom and on the right. */
static int real_size(AVCodecParameters *par, const cb_snapshot *s, int stream)
{
    int i = 0;
    while (i < s->n && s->pkts[i]->stream_index != stream)
        i++;
    if (par->codec_id != AV_CODEC_ID_AV1 || i == s->n)
        return 0;
    AVCodecParserContext *parser = av_parser_init(par->codec_id);
    AVCodecContext *x = avcodec_alloc_context3(NULL);
    int r = 0;
    if (parser && x && avcodec_parameters_to_context(x, par) >= 0)
    {
        uint8_t *data;
        int size;
        parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
        av_parser_parse2(parser, x, &data, &size, s->pkts[i]->data, s->pkts[i]->size, 0, 0, 0);
        const int right = parser->width - par->width, bottom = parser->height - par->height;
        if (right >= 0 && bottom >= 0 && right + bottom > 0)
        {
            const AVPacketSideData *d = av_packet_side_data_new(&par->coded_side_data, &par->nb_coded_side_data,
                                                                AV_PKT_DATA_FRAME_CROPPING, 16, 0);
            if (d)
            { /* top, bottom, left, right */
                AV_WL32(d->data, 0);
                AV_WL32(d->data + 4, bottom);
                AV_WL32(d->data + 8, 0);
                AV_WL32(d->data + 12, right);
                LOGN("the graphics card made the frames %dx%d; the file tells players to show %dx%d of that", parser->width,
                     parser->height, par->width, par->height);
                par->width = parser->width;
                par->height = parser->height;
            }
            else
                r = AVERROR(ENOMEM);
        }
    }
    av_parser_close(parser);
    avcodec_free_context(&x);
    return r;
}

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

    for (int i = 0; i < n_streams; i++)
    {
        const AVCodecContext *enc = streams[i].enc;
        AVStream *st = avformat_new_stream(f, NULL);
        if (!st)
        {
            r = AVERROR(ENOMEM);
            goto done;
        }
        if ((r = avcodec_parameters_from_context(st->codecpar, enc)) < 0)
            goto done;
        if (enc->codec_type == AVMEDIA_TYPE_VIDEO && (r = real_size(st->codecpar, snap, i)) < 0)
            goto done;
        /* The encoder's start-up padding is long gone from the buffer. */
        st->codecpar->initial_padding = 0;
        /* Matroska has no times before 0. It moves the sound by this much, and
         * players move it back and skip it. */
        if (!mp4 && enc->codec_type == AVMEDIA_TYPE_AUDIO)
            st->codecpar->initial_padding = before_start(snap, i, enc);
        st->codecpar->codec_tag = mp4 && enc->codec_id == AV_CODEC_ID_HEVC
                                    ? MKTAG('h', 'v', 'c', '1')
                                    : 0;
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
    if (!(pkt = av_packet_alloc()))
    {
        r = AVERROR(ENOMEM);
        goto done;
    }
    for (int i = 0; i < snap->n; i++)
    {
        if ((r = av_packet_ref(pkt, snap->pkts[i])) < 0)
            goto done;
        AVStream *st = f->streams[pkt->stream_index];
        const AVCodecContext *enc = streams[pkt->stream_index].enc;
        if (!wanted(snap, pkt, enc))
        {
            av_packet_unref(pkt);
            continue;
        }
        if (enc->codec_type == AVMEDIA_TYPE_AUDIO && snap->end_us != CB_RING_ALL)
        {
            int64_t end = av_rescale_q(snap->end_us, AV_TIME_BASE_Q, pkt->time_base);
            if (pkt->pts < end && pkt->pts + pkt->duration > end)
                cut_end(pkt, (int)(pkt->pts + pkt->duration - end));
        }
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
    if (f->pb)
    {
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
