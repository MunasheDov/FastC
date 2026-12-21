#include "mp_fixtures.h"
#include "mp_harness.h"
#include "pcm.h"

static f64 mp_fx_sin(f64 x) {
    return __builtin_sin(x);
}

static void put_u16_le_at(u8 *p, u16 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
}

static void put_u32_le_at(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
    p[2] = (u8)((v >> 16) & 0xFFu);
    p[3] = (u8)((v >> 24) & 0xFFu);
}

static void put_u32_be_at(u8 *p, u32 v) {
    p[0] = (u8)((v >> 24) & 0xFFu);
    p[1] = (u8)((v >> 16) & 0xFFu);
    p[2] = (u8)((v >> 8) & 0xFFu);
    p[3] = (u8)(v & 0xFFu);
}

void mp_buf_free(MpBuf *b) {
    if (!b) return;
    os_mem_free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

b32 mp_buf_reserve(MpBuf *b, usize need) {
    if (need <= b->cap) return 1;
    usize next = b->cap ? b->cap : 256u;
    while (next < need) {
        if (next > (usize)1 << 30) return 0;
        next *= 2u;
    }
    u8 *grown = (u8 *)os_mem_realloc(b->data, next);
    if (!grown) return 0;
    b->data = grown;
    b->cap = next;
    return 1;
}

void mp_buf_put(MpBuf *b, const void *data, usize len) {
    if (!b || len == 0u) return;
    if (!mp_buf_reserve(b, b->len + len)) return;
    MemoryCopy(b->data + b->len, data, len);
    b->len += len;
}

void mp_buf_cstr(MpBuf *b, const char *s) {
    mp_buf_put(b, s, (usize)cstr_len(s));
}

void mp_buf_u8(MpBuf *b, u8 v) {
    mp_buf_put(b, &v, 1u);
}

void mp_buf_u16_le(MpBuf *b, u16 v) {
    u8 t[2];
    put_u16_le_at(t, v);
    mp_buf_put(b, t, 2u);
}

void mp_buf_u32_le(MpBuf *b, u32 v) {
    u8 t[4];
    put_u32_le_at(t, v);
    mp_buf_put(b, t, 4u);
}

void mp_buf_u32_be(MpBuf *b, u32 v) {
    u8 t[4];
    put_u32_be_at(t, v);
    mp_buf_put(b, t, 4u);
}

void mp_buf_u64_le(MpBuf *b, u64 v) {
    u8 t[8];
    for (i32 i = 0; i < 8; i++) t[i] = (u8)((v >> (i * 8)) & 0xFFu);
    mp_buf_put(b, t, 8u);
}

void mp_buf_u64_be(MpBuf *b, u64 v) {
    u8 t[8];
    for (i32 i = 0; i < 8; i++) t[i] = (u8)((v >> ((7 - i) * 8)) & 0xFFu);
    mp_buf_put(b, t, 8u);
}

void mp_buf_f64_be(MpBuf *b, f64 v) {
    u64 bits = 0;
    MemoryCopy(&bits, &v, sizeof(bits));
    mp_buf_u64_be(b, bits);
}

static u32 synchsafe(u32 n) {
    return (((n >> 21) & 0x7Fu) << 24) | (((n >> 14) & 0x7Fu) << 16) |
           (((n >> 7) & 0x7Fu) << 8) | (n & 0x7Fu);
}

void mp_buf_id3v23(MpBuf *b, const char *fid, const void *payload, usize len) {
    mp_buf_put(b, fid, 4u);
    mp_buf_u32_be(b, (u32)len);
    mp_buf_u8(b, 0u);
    mp_buf_u8(b, 0u);
    mp_buf_put(b, payload, len);
}

void mp_buf_id3v24(MpBuf *b, const char *fid, const void *payload, usize len) {
    mp_buf_put(b, fid, 4u);
    mp_buf_u32_be(b, synchsafe((u32)len));
    mp_buf_u8(b, 0u);
    mp_buf_u8(b, 0u);
    mp_buf_put(b, payload, len);
}

static b32 write_wav_bytes(const char *path, const u8 *pcm, u32 frames, u32 rate,
                           u16 channels, u16 bits) {
    u32 data_len = frames * (u32)channels * ((u32)bits / 8u);
    usize total = 44u + (usize)data_len;
    u8 *buf = (u8 *)os_mem_alloc(total);
    if (!buf) return 0;
    MemoryZero(buf, 44u);
    MemoryCopy(buf, "RIFF", 4u);
    put_u32_le_at(buf + 4u, (u32)(36u + data_len));
    MemoryCopy(buf + 8u, "WAVE", 4u);
    MemoryCopy(buf + 12u, "fmt ", 4u);
    put_u32_le_at(buf + 16u, 16u);
    put_u16_le_at(buf + 20u, 1u);
    put_u16_le_at(buf + 22u, channels);
    put_u32_le_at(buf + 24u, rate);
    put_u32_le_at(buf + 28u, rate * (u32)channels * ((u32)bits / 8u));
    put_u16_le_at(buf + 32u, (u16)(channels * ((u16)bits / 8u)));
    put_u16_le_at(buf + 34u, bits);
    MemoryCopy(buf + 36u, "data", 4u);
    put_u32_le_at(buf + 40u, data_len);
    if (pcm && data_len) MemoryCopy(buf + 44u, pcm, data_len);
    b32 ok = mp_write_file(path, buf, total);
    os_mem_free(buf);
    return ok;
}

b32 mp_fx_write_pcm(const char *path, f64 dur_sec, f64 freq, u32 rate, f64 lead, f64 trail) {
    u32 c_lead = (u32)(lead * (f64)rate);
    u32 c_tone = (u32)(dur_sec * (f64)rate);
    u32 c_trail = (u32)(trail * (f64)rate);
    u32 frames = c_lead + c_tone + c_trail;
    if (frames > (u32)PCM_LIMIT) return 0;
    usize bytes = (usize)frames * 4u;
    u8 *pcm = (u8 *)os_mem_alloc(bytes ? bytes : 1u);
    if (!pcm) return 0;
    b32 ok = fixture_pcm(pcm, bytes, c_lead, c_tone, c_trail, freq, rate);
    if (ok) ok = mp_write_file(path, pcm, bytes);
    os_mem_free(pcm);
    return ok;
}

b32 mp_fx_write_wav_padded(const char *path, f64 lead, f64 tone, f64 trail, f64 freq) {
    u32 rate = 48000u;
    u32 c_lead = (u32)(lead * (f64)rate);
    u32 c_tone = (u32)(tone * (f64)rate);
    u32 c_trail = (u32)(trail * (f64)rate);
    u32 frames = c_lead + c_tone + c_trail;
    if (frames > (u32)PCM_LIMIT) return 0;
    usize bytes = (usize)frames * 4u;
    u8 *pcm = (u8 *)os_mem_alloc(bytes ? bytes : 1u);
    if (!pcm) return 0;
    b32 ok = fixture_pcm(pcm, bytes, c_lead, c_tone, c_trail, freq, rate);
    if (ok) ok = write_wav_bytes(path, pcm, frames, rate, 2u, 16u);
    os_mem_free(pcm);
    return ok;
}

b32 mp_fx_write_wav(const char *path, f64 dur_sec, f64 freq) {
    return mp_fx_write_wav_padded(path, 0.0, dur_sec, 0.0, freq);
}

b32 mp_fx_write_tagged_wav(const char *path, f64 dur_sec, const char *const *pairs, i32 pair_count) {
    if (!mp_fx_write_wav(path, dur_sec, 440.0)) return 0;
    MpBuf info;
    MemoryZeroStruct(&info);
    mp_buf_cstr(&info, "INFO");
    for (i32 i = 0; i < pair_count; i++) {
        const char *key = pairs[i * 2];
        const char *val = pairs[i * 2 + 1];
        usize vlen = (usize)cstr_len(val) + 1u;
        mp_buf_put(&info, key, 4u);
        mp_buf_u32_le(&info, (u32)vlen);
        mp_buf_put(&info, val, vlen);
        if (vlen & 1u) mp_buf_u8(&info, 0u);
    }
    usize flen = 0;
    u8 *raw = os_file_read_alloc(path, 4u * 1024u * 1024u, &flen);
    b32 ok = raw != NULL;
    if (ok) {
        MpBuf out;
        MemoryZeroStruct(&out);
        mp_buf_put(&out, raw, flen);
        mp_buf_cstr(&out, "LIST");
        mp_buf_u32_le(&out, (u32)info.len);
        mp_buf_put(&out, info.data, info.len);
        put_u32_le_at(out.data + 4u, (u32)(out.len - 8u));
        ok = mp_write_file(path, out.data, out.len);
        mp_buf_free(&out);
    }
    os_mem_free(raw);
    mp_buf_free(&info);
    return ok;
}

b32 mp_fx_write_tagged_mp3(const char *path, i32 version, const MpBuf *body) {
    MpBuf out;
    MemoryZeroStruct(&out);
    static const u8 mp3_frame[417] = {0xFF, 0xFB, 0x90, 0x00};
    mp_buf_cstr(&out, "ID3");
    mp_buf_u8(&out, (u8)version);
    mp_buf_u8(&out, 0u);
    mp_buf_u8(&out, 0u);
    mp_buf_u32_be(&out, synchsafe((u32)(body ? body->len : 0u)));
    if (body && body->len) mp_buf_put(&out, body->data, body->len);
    for (i32 i = 0; i < 24; i++) mp_buf_put(&out, mp3_frame, sizeof(mp3_frame));
    b32 ok = mp_write_file(path, out.data, out.len);
    mp_buf_free(&out);
    return ok;
}

b32 mp_fx_write_tagged_flac(const char *path, const char *const *comments, i32 count) {
    MpBuf out;
    MemoryZeroStruct(&out);
    u32 rate = 44100u;
    u32 total = 88200u;
    u8 si[34];
    MemoryZero(si, sizeof(si));
    si[0] = 0x10;
    si[1] = 0x00;
    si[2] = 0x10;
    si[3] = 0x00;
    u64 val = ((u64)rate << 44) | (1ULL << 41) | (15ULL << 36) | (u64)total;
    for (i32 i = 0; i < 8; i++) si[10 + i] = (u8)((val >> ((7 - i) * 8)) & 0xFFu);
    mp_buf_cstr(&out, "fLaC");
    u8 b0[4] = {0x00u, 0x00u, 0x00u, 34u};
    mp_buf_put(&out, b0, 4u);
    mp_buf_put(&out, si, sizeof(si));

    MpBuf vc;
    MemoryZeroStruct(&vc);
    const char *vendor = "fastc-test";
    mp_buf_u32_le(&vc, (u32)cstr_len(vendor));
    mp_buf_cstr(&vc, vendor);
    mp_buf_u32_le(&vc, (u32)count);
    for (i32 i = 0; i < count; i++) {
        usize clen = (usize)cstr_len(comments[i]);
        mp_buf_u32_le(&vc, (u32)clen);
        mp_buf_put(&vc, comments[i], clen);
    }
    u8 b1[4] = {0x84u, (u8)((vc.len >> 16) & 0xFFu),
                (u8)((vc.len >> 8) & 0xFFu), (u8)(vc.len & 0xFFu)};
    mp_buf_put(&out, b1, 4u);
    mp_buf_put(&out, vc.data, vc.len);
    b32 ok = mp_write_file(path, out.data, out.len);
    mp_buf_free(&vc);
    mp_buf_free(&out);
    return ok;
}

static void mp_buf_track(MpBuf *out, const u8 *data, usize len) {
    mp_buf_cstr(out, "MTrk");
    mp_buf_u32_be(out, (u32)len);
    mp_buf_put(out, data, len);
}

b32 mp_fx_write_test_midi(const char *path, const char *title) {
    MpBuf t0;
    MpBuf t1;
    MpBuf out;
    MemoryZeroStruct(&t0);
    MemoryZeroStruct(&t1);
    MemoryZeroStruct(&out);
    u8 title_head[4] = {0x00u, 0xFFu, 0x03u, (u8)cstr_len(title)};
    mp_buf_put(&t0, title_head, 4u);
    mp_buf_cstr(&t0, title);
    static const u8 tempo_and_end[] = {0x00u, 0xFFu, 0x51u, 0x03u, 0x07u, 0xA1u, 0x20u,
                                       0x00u, 0xFFu, 0x2Fu, 0x00u};
    mp_buf_put(&t0, tempo_and_end, sizeof(tempo_and_end));
    static const u8 notes[] = {0x00u, 0xC0u, 0x00u,
                               0x00u, 0x90u, 0x45u, 0x64u,
                               0x87u, 0x40u, 0x80u, 0x45u, 0x00u,
                               0x00u, 0xFFu, 0x2Fu, 0x00u};
    mp_buf_put(&t1, notes, sizeof(notes));
    mp_buf_cstr(&out, "MThd");
    mp_buf_u32_be(&out, 6u);
    mp_buf_u16_le(&out, 1u);
    mp_buf_u16_le(&out, 2u);
    mp_buf_u16_le(&out, 480u);
    /* MThd multi-byte fields are big-endian; rewrite bytes 8..13. */
    out.data[8] = 0u;
    out.data[9] = 1u;
    out.data[10] = 0u;
    out.data[11] = 2u;
    out.data[12] = 0x01u;
    out.data[13] = 0xE0u;
    mp_buf_track(&out, t0.data, t0.len);
    mp_buf_track(&out, t1.data, t1.len);
    b32 ok = mp_write_file(path, out.data, out.len);
    mp_buf_free(&t0);
    mp_buf_free(&t1);
    mp_buf_free(&out);
    return ok;
}

static void ogg_page(MpBuf *out, const u8 *payload, usize len, u64 granule,
                     u32 serial, u32 seq, u8 header_type, b32 terminate) {
    u8 segs[300];
    usize nsegs = 0;
    usize rem = len;
    while (rem >= 255u && nsegs < sizeof(segs) - 1u) {
        segs[nsegs++] = 255u;
        rem -= 255u;
    }
    if ((terminate || rem > 0u) && nsegs < sizeof(segs)) segs[nsegs++] = (u8)rem;
    mp_buf_cstr(out, "OggS");
    mp_buf_u8(out, 0u);
    mp_buf_u8(out, header_type);
    mp_buf_u64_le(out, granule);
    mp_buf_u32_le(out, serial);
    mp_buf_u32_le(out, seq);
    mp_buf_u32_le(out, 0u);
    mp_buf_u8(out, (u8)nsegs);
    mp_buf_put(out, segs, nsegs);
    mp_buf_put(out, payload, len);
}

b32 mp_fx_write_ogg_opus(const char *path, const char *artist, const char *mood,
                         i32 samples_48k, i32 big_art_bytes) {
    MpBuf out;
    MpBuf tags;
    MemoryZeroStruct(&out);
    MemoryZeroStruct(&tags);
    u8 head[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1u, 2u};
    put_u16_le_at(head + 10u, 312u);
    put_u32_le_at(head + 12u, 48000u);
    put_u16_le_at(head + 16u, 0u);
    head[18] = 0u;
    mp_buf_cstr(&tags, "OpusTags");
    const char *vend = "fastc";
    mp_buf_u32_le(&tags, (u32)cstr_len(vend));
    mp_buf_cstr(&tags, vend);
    char artist_comment[512];
    char mood_comment[512];
    cstr_fmt(artist_comment, sizeof(artist_comment), "ARTIST=%s", artist);
    cstr_fmt(mood_comment, sizeof(mood_comment), "MOOD=%s", mood);
    i32 clist = big_art_bytes > 0 ? 3 : 2;
    mp_buf_u32_le(&tags, (u32)clist);
    mp_buf_u32_le(&tags, (u32)cstr_len(artist_comment));
    mp_buf_cstr(&tags, artist_comment);
    mp_buf_u32_le(&tags, (u32)cstr_len(mood_comment));
    mp_buf_cstr(&tags, mood_comment);
    if (big_art_bytes > 0) {
        const char *prefix = "METADATA_BLOCK_PICTURE=";
        mp_buf_u32_le(&tags, (u32)(cstr_len(prefix) + big_art_bytes));
        mp_buf_cstr(&tags, prefix);
        for (i32 i = 0; i < big_art_bytes; i++) mp_buf_u8(&tags, 'A');
    }
    ogg_page(&out, head, sizeof(head), 0u, 0x12345678u, 0u, 0x02u, 1);
    usize off = 0u;
    u32 pno = 1u;
    while (off < tags.len) {
        usize chunk = tags.len - off;
        if (chunk > 4080u) chunk = 4080u;
        u8 cont = off > 0u ? 0x01u : 0x00u;
        off += chunk;
        ogg_page(&out, tags.data + off - chunk, chunk, 0u, 0x12345678u, pno, cont,
                 off >= tags.len);
        pno++;
    }
    static const u8 pkt[8] = {0xFCu, 0x88u, 0x42u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u};
    i32 n_pkts = samples_48k / 960;
    if (n_pkts < 10) n_pkts = 10;
    i32 idx = 0;
    u64 gran = 0u;
    while (idx < n_pkts) {
        i32 batch = n_pkts - idx;
        if (batch > 10) batch = 10;
        idx += batch;
        gran += (u64)batch * 960u;
        u8 fl = idx >= n_pkts ? 0x04u : 0x00u;
        u8 segs[16];
        for (i32 b = 0; b < batch; b++) segs[b] = sizeof(pkt);
        mp_buf_cstr(&out, "OggS");
        mp_buf_u8(&out, 0u);
        mp_buf_u8(&out, fl);
        mp_buf_u64_le(&out, gran + 312u);
        mp_buf_u32_le(&out, 0x12345678u);
        mp_buf_u32_le(&out, pno);
        mp_buf_u32_le(&out, 0u);
        mp_buf_u8(&out, (u8)batch);
        mp_buf_put(&out, segs, (usize)batch);
        for (i32 b = 0; b < batch; b++) mp_buf_put(&out, pkt, sizeof(pkt));
        pno++;
    }
    b32 ok = mp_write_file(path, out.data, out.len);
    mp_buf_free(&tags);
    mp_buf_free(&out);
    return ok;
}

static void box_begin(MpBuf *b, const char *type, usize *start) {
    *start = b->len;
    mp_buf_u32_be(b, 0u);
    mp_buf_put(b, type, 4u);
}

static void box_end(MpBuf *b, usize start) {
    put_u32_be_at(b->data + start, (u32)(b->len - start));
}

static void mp4_itunes_box(MpBuf *out, const char *atom, const char *val) {
    usize atom_start = 0;
    usize data_box = 0;
    box_begin(out, atom, &atom_start);
    box_begin(out, "data", &data_box);
    mp_buf_u32_be(out, 1u);
    mp_buf_u32_be(out, 0u);
    mp_buf_cstr(out, val);
    box_end(out, data_box);
    box_end(out, atom_start);
}

b32 mp_fx_write_mp4(const char *path, const char *artist, const char *title, b32 include_video) {
    MpBuf out;
    MemoryZeroStruct(&out);
    usize s = 0;
    box_begin(&out, "ftyp", &s);
    static const char ftyp_body[] = "M4A \0\0\0\0M4A isom";
    mp_buf_put(&out, ftyp_body, 16u);
    box_end(&out, s);
    box_begin(&out, "mdat", &s);
    for (i32 i = 0; i < 64; i++) mp_buf_u8(&out, 0u);
    box_end(&out, s);
    usize moov = 0;
    box_begin(&out, "moov", &moov);
    usize mvhd = 0;
    box_begin(&out, "mvhd", &mvhd);
    mp_buf_u32_be(&out, 0u);
    mp_buf_u32_be(&out, 0u);
    mp_buf_u32_be(&out, 0u);
    mp_buf_u32_be(&out, 1000u);
    mp_buf_u32_be(&out, 3000u);
    mp_buf_u32_be(&out, 0x00010000u);
    for (i32 i = 0; i < 76; i++) mp_buf_u8(&out, 0u);
    box_end(&out, mvhd);
    if (include_video) {
        usize trak = 0;
        usize mdia = 0;
        usize mdhd = 0;
        usize hdlr = 0;
        box_begin(&out, "trak", &trak);
        box_begin(&out, "mdia", &mdia);
        box_begin(&out, "mdhd", &mdhd);
        mp_buf_u32_be(&out, 0u);
        mp_buf_u32_be(&out, 0u);
        mp_buf_u32_be(&out, 0u);
        mp_buf_u32_be(&out, 90000u);
        mp_buf_u32_be(&out, 270000u);
        mp_buf_u32_be(&out, 0u);
        box_end(&out, mdhd);
        box_begin(&out, "hdlr", &hdlr);
        mp_buf_u32_be(&out, 0u);
        mp_buf_u32_be(&out, 0u);
        mp_buf_cstr(&out, "vide");
        for (i32 i = 0; i < 13; i++) mp_buf_u8(&out, 0u);
        box_end(&out, hdlr);
        box_end(&out, mdia);
        box_end(&out, trak);
    }
    usize trak = 0;
    usize mdia = 0;
    usize mdhd = 0;
    usize hdlr = 0;
    usize minf = 0;
    usize stbl = 0;
    usize stsd = 0;
    usize mp4a = 0;
    box_begin(&out, "trak", &trak);
    box_begin(&out, "mdia", &mdia);
    box_begin(&out, "mdhd", &mdhd);
    mp_buf_u32_be(&out, 0u);
    mp_buf_u32_be(&out, 0u);
    mp_buf_u32_be(&out, 0u);
    mp_buf_u32_be(&out, 48000u);
    mp_buf_u32_be(&out, 144000u);
    mp_buf_u32_be(&out, 0u);
    box_end(&out, mdhd);
    box_begin(&out, "hdlr", &hdlr);
    mp_buf_u32_be(&out, 0u);
    mp_buf_u32_be(&out, 0u);
    mp_buf_cstr(&out, "soun");
    for (i32 i = 0; i < 13; i++) mp_buf_u8(&out, 0u);
    box_end(&out, hdlr);
    box_begin(&out, "minf", &minf);
    box_begin(&out, "stbl", &stbl);
    box_begin(&out, "stsd", &stsd);
    mp_buf_u32_be(&out, 0u);
    mp_buf_u32_be(&out, 1u);
    box_begin(&out, "mp4a", &mp4a);
    for (i32 i = 0; i < 6; i++) mp_buf_u8(&out, 0u);
    mp_buf_u16_le(&out, 1u);
    for (i32 i = 0; i < 8; i++) mp_buf_u8(&out, 0u);
    mp_buf_u16_le(&out, 2u);
    mp_buf_u16_le(&out, 16u);
    mp_buf_u32_le(&out, 0u);
    mp_buf_u32_le(&out, 48000u << 16);
    box_end(&out, mp4a);
    box_end(&out, stsd);
    box_end(&out, stbl);
    box_end(&out, minf);
    box_end(&out, mdia);
    box_end(&out, trak);
    usize udta = 0;
    usize meta = 0;
    usize ilst = 0;
    box_begin(&out, "udta", &udta);
    box_begin(&out, "meta", &meta);
    mp_buf_u32_be(&out, 0u);
    box_begin(&out, "ilst", &ilst);
    mp4_itunes_box(&out, "\xA9" "ART", artist);
    mp4_itunes_box(&out, "\xA9" "nam", title);
    box_end(&out, ilst);
    box_end(&out, meta);
    box_end(&out, udta);
    box_end(&out, moov);
    b32 ok = mp_write_file(path, out.data, out.len);
    mp_buf_free(&out);
    return ok;
}

static void ebml_size(MpBuf *b, usize n) {
    if (n < 0x7Fu) {
        mp_buf_u8(b, (u8)(0x80u | n));
    } else if (n < 0x3FFFu) {
        u8 t[2];
        t[0] = (u8)(0x40u | ((n >> 8) & 0x3Fu));
        t[1] = (u8)(n & 0xFFu);
        mp_buf_put(b, t, 2u);
    } else {
        u8 t[4];
        put_u32_be_at(t, (u32)(0x10000000u | (u32)n));
        mp_buf_put(b, t, 4u);
    }
}

static void ebml_elem(MpBuf *out, const u8 *eid, usize eid_len, const MpBuf *body) {
    mp_buf_put(out, eid, eid_len);
    ebml_size(out, body ? body->len : 0u);
    if (body && body->len) mp_buf_put(out, body->data, body->len);
}

static void ebml_elem_raw(MpBuf *out, const u8 *eid, usize eid_len, const void *body, usize len) {
    mp_buf_put(out, eid, eid_len);
    ebml_size(out, len);
    if (len) mp_buf_put(out, body, len);
}

b32 mp_fx_write_webm(const char *path, const char *artist, const char *title, b32 include_duration) {
    MpBuf out;
    MpBuf ebml_body;
    MpBuf ebml;
    MpBuf info_body;
    MpBuf info;
    MpBuf vtrack_body;
    MpBuf vtrack;
    MpBuf audio_body;
    MpBuf audio_el;
    MpBuf atrack_body;
    MpBuf atrack;
    MpBuf tracks_body;
    MpBuf tracks;
    MpBuf st_art_body;
    MpBuf st_art;
    MpBuf st_tit_body;
    MpBuf st_tit;
    MpBuf ss_body;
    MpBuf ss;
    MpBuf tags_body;
    MpBuf tags;
    MpBuf vblk_body;
    MpBuf vblk;
    MpBuf pcm_payload;
    MpBuf sblk_body;
    MpBuf sblk;
    MpBuf c0_body;
    MpBuf c0;
    MpBuf c1_body;
    MpBuf c1;
    MpBuf seg_body;
    MpBuf seg;
    MemoryZeroStruct(&out);
    MemoryZeroStruct(&ebml_body);
    MemoryZeroStruct(&ebml);
    MemoryZeroStruct(&info_body);
    MemoryZeroStruct(&info);
    MemoryZeroStruct(&vtrack_body);
    MemoryZeroStruct(&vtrack);
    MemoryZeroStruct(&audio_body);
    MemoryZeroStruct(&audio_el);
    MemoryZeroStruct(&atrack_body);
    MemoryZeroStruct(&atrack);
    MemoryZeroStruct(&tracks_body);
    MemoryZeroStruct(&tracks);
    MemoryZeroStruct(&st_art_body);
    MemoryZeroStruct(&st_art);
    MemoryZeroStruct(&st_tit_body);
    MemoryZeroStruct(&st_tit);
    MemoryZeroStruct(&ss_body);
    MemoryZeroStruct(&ss);
    MemoryZeroStruct(&tags_body);
    MemoryZeroStruct(&tags);
    MemoryZeroStruct(&vblk_body);
    MemoryZeroStruct(&vblk);
    MemoryZeroStruct(&pcm_payload);
    MemoryZeroStruct(&sblk_body);
    MemoryZeroStruct(&sblk);
    MemoryZeroStruct(&c0_body);
    MemoryZeroStruct(&c0);
    MemoryZeroStruct(&c1_body);
    MemoryZeroStruct(&c1);
    MemoryZeroStruct(&seg_body);
    MemoryZeroStruct(&seg);

    static const u8 eid_ebml[] = {0x1A, 0x45, 0xDF, 0xA3};
    static const u8 eid_doctype[] = {0x42, 0x82};
    static const u8 eid_info[] = {0x15, 0x49, 0xA9, 0x66};
    static const u8 eid_tscale[] = {0x2A, 0xD7, 0xB1};
    static const u8 eid_dur[] = {0x44, 0x89};
    static const u8 eid_tracks[] = {0x16, 0x54, 0xAE, 0x6B};
    static const u8 eid_track[] = {0xAE};
    static const u8 eid_num[] = {0xD7};
    static const u8 eid_type[] = {0x83};
    static const u8 eid_codec[] = {0x86};
    static const u8 eid_audio[] = {0xE1};
    static const u8 eid_srate[] = {0xB5};
    static const u8 eid_ch[] = {0x9F};
    static const u8 eid_depth[] = {0x62, 0x64};
    static const u8 eid_tags[] = {0x12, 0x54, 0xC3, 0x67};
    static const u8 eid_tag[] = {0x73, 0x73};
    static const u8 eid_simple[] = {0x67, 0xC8};
    static const u8 eid_name[] = {0x45, 0xA3};
    static const u8 eid_string[] = {0x44, 0x87};
    static const u8 eid_cluster[] = {0x1F, 0x43, 0xB6, 0x75};
    static const u8 eid_time[] = {0xE7};
    static const u8 eid_block[] = {0xA3};
    static const u8 eid_seg[] = {0x18, 0x53, 0x80, 0x67};

    ebml_elem_raw(&ebml_body, eid_doctype, sizeof(eid_doctype), "webm", 4u);
    ebml_elem(&ebml, eid_ebml, sizeof(eid_ebml), &ebml_body);

    MpBuf tscale;
    MemoryZeroStruct(&tscale);
    mp_buf_u32_be(&tscale, 1000000u);
    ebml_elem(&info_body, eid_tscale, sizeof(eid_tscale), &tscale);
    mp_buf_free(&tscale);
    if (include_duration) {
        MpBuf dur;
        MemoryZeroStruct(&dur);
        mp_buf_f64_be(&dur, 1000.0);
        ebml_elem(&info_body, eid_dur, sizeof(eid_dur), &dur);
        mp_buf_free(&dur);
    }
    ebml_elem(&info, eid_info, sizeof(eid_info), &info_body);

    {
        MpBuf num;
        MpBuf type;
        MpBuf codec;
        MemoryZeroStruct(&num);
        MemoryZeroStruct(&type);
        MemoryZeroStruct(&codec);
        mp_buf_u8(&num, 1u);
        mp_buf_u8(&type, 1u);
        mp_buf_cstr(&codec, "V_VP9");
        ebml_elem(&vtrack_body, eid_num, sizeof(eid_num), &num);
        ebml_elem(&vtrack_body, eid_type, sizeof(eid_type), &type);
        ebml_elem(&vtrack_body, eid_codec, sizeof(eid_codec), &codec);
        ebml_elem(&vtrack, eid_track, sizeof(eid_track), &vtrack_body);
        mp_buf_free(&num);
        mp_buf_free(&type);
        mp_buf_free(&codec);
    }

    {
        MpBuf sr;
        MpBuf ch;
        MpBuf depth;
        MemoryZeroStruct(&sr);
        MemoryZeroStruct(&ch);
        MemoryZeroStruct(&depth);
        mp_buf_f64_be(&sr, 48000.0);
        mp_buf_u8(&ch, 2u);
        mp_buf_u8(&depth, 0x10u);
        ebml_elem(&audio_body, eid_srate, sizeof(eid_srate), &sr);
        ebml_elem(&audio_body, eid_ch, sizeof(eid_ch), &ch);
        ebml_elem(&audio_body, eid_depth, sizeof(eid_depth), &depth);
        ebml_elem(&audio_el, eid_audio, sizeof(eid_audio), &audio_body);
        mp_buf_free(&sr);
        mp_buf_free(&ch);
        mp_buf_free(&depth);
    }

    {
        MpBuf num;
        MpBuf type;
        MpBuf codec;
        MemoryZeroStruct(&num);
        MemoryZeroStruct(&type);
        MemoryZeroStruct(&codec);
        mp_buf_u8(&num, 2u);
        mp_buf_u8(&type, 2u);
        mp_buf_cstr(&codec, "A_PCM/INT/LIT");
        ebml_elem(&atrack_body, eid_num, sizeof(eid_num), &num);
        ebml_elem(&atrack_body, eid_type, sizeof(eid_type), &type);
        ebml_elem(&atrack_body, eid_codec, sizeof(eid_codec), &codec);
        mp_buf_put(&atrack_body, audio_el.data, audio_el.len);
        ebml_elem(&atrack, eid_track, sizeof(eid_track), &atrack_body);
        mp_buf_free(&num);
        mp_buf_free(&type);
        mp_buf_free(&codec);
    }

    mp_buf_put(&tracks_body, vtrack.data, vtrack.len);
    mp_buf_put(&tracks_body, atrack.data, atrack.len);
    ebml_elem(&tracks, eid_tracks, sizeof(eid_tracks), &tracks_body);

    ebml_elem_raw(&st_art_body, eid_name, sizeof(eid_name), "ARTIST", 6u);
    ebml_elem_raw(&st_art_body, eid_string, sizeof(eid_string), artist, (usize)cstr_len(artist));
    ebml_elem(&st_art, eid_simple, sizeof(eid_simple), &st_art_body);
    ebml_elem_raw(&st_tit_body, eid_name, sizeof(eid_name), "TITLE", 5u);
    ebml_elem_raw(&st_tit_body, eid_string, sizeof(eid_string), title, (usize)cstr_len(title));
    ebml_elem(&st_tit, eid_simple, sizeof(eid_simple), &st_tit_body);
    mp_buf_put(&ss_body, st_art.data, st_art.len);
    mp_buf_put(&ss_body, st_tit.data, st_tit.len);
    ebml_elem(&ss, eid_tag, sizeof(eid_tag), &ss_body);
    ebml_elem(&tags, eid_tags, sizeof(eid_tags), &ss);

    mp_buf_put(&vblk_body, "\x81\x00\x00\x80", 4u);
    for (i32 i = 0; i < 73728; i++) mp_buf_u8(&vblk_body, 0xAAu);
    ebml_elem(&vblk, eid_block, sizeof(eid_block), &vblk_body);

    for (i32 i = 0; i < 960; i++) {
        i32 sv = (i32)(8000.0 * mp_fx_sin(6.283185307179586 * 440.0 * (f64)i / 48000.0));
        mp_buf_u16_le(&pcm_payload, (u16)(i16)sv);
        mp_buf_u16_le(&pcm_payload, (u16)(i16)sv);
    }
    mp_buf_put(&sblk_body, "\x82\x00\x00\x00", 4u);
    mp_buf_put(&sblk_body, pcm_payload.data, pcm_payload.len);
    ebml_elem(&sblk, eid_block, sizeof(eid_block), &sblk_body);

    {
        u8 tzero[1] = {0u};
        ebml_elem_raw(&c0_body, eid_time, sizeof(eid_time), tzero, 1u);
    }
    mp_buf_put(&c0_body, vblk.data, vblk.len);
    for (i32 i = 0; i < 8; i++) mp_buf_put(&c0_body, sblk.data, sblk.len);
    ebml_elem(&c0, eid_cluster, sizeof(eid_cluster), &c0_body);

    {
        u8 t1200[2] = {0x04u, 0xB0u};
        ebml_elem_raw(&c1_body, eid_time, sizeof(eid_time), t1200, 2u);
    }
    for (i32 i = 0; i < 8; i++) mp_buf_put(&c1_body, sblk.data, sblk.len);
    ebml_elem(&c1, eid_cluster, sizeof(eid_cluster), &c1_body);

    mp_buf_put(&seg_body, info.data, info.len);
    mp_buf_put(&seg_body, tracks.data, tracks.len);
    mp_buf_put(&seg_body, tags.data, tags.len);
    mp_buf_put(&seg_body, c0.data, c0.len);
    mp_buf_put(&seg_body, c1.data, c1.len);
    ebml_elem(&seg, eid_seg, sizeof(eid_seg), &seg_body);
    mp_buf_put(&out, ebml.data, ebml.len);
    mp_buf_put(&out, seg.data, seg.len);

    b32 ok = mp_write_file(path, out.data, out.len);
    mp_buf_free(&out);
    mp_buf_free(&ebml_body);
    mp_buf_free(&ebml);
    mp_buf_free(&info_body);
    mp_buf_free(&info);
    mp_buf_free(&vtrack_body);
    mp_buf_free(&vtrack);
    mp_buf_free(&audio_body);
    mp_buf_free(&audio_el);
    mp_buf_free(&atrack_body);
    mp_buf_free(&atrack);
    mp_buf_free(&tracks_body);
    mp_buf_free(&tracks);
    mp_buf_free(&st_art_body);
    mp_buf_free(&st_art);
    mp_buf_free(&st_tit_body);
    mp_buf_free(&st_tit);
    mp_buf_free(&ss_body);
    mp_buf_free(&ss);
    mp_buf_free(&tags_body);
    mp_buf_free(&tags);
    mp_buf_free(&vblk_body);
    mp_buf_free(&vblk);
    mp_buf_free(&pcm_payload);
    mp_buf_free(&sblk_body);
    mp_buf_free(&sblk);
    mp_buf_free(&c0_body);
    mp_buf_free(&c0);
    mp_buf_free(&c1_body);
    mp_buf_free(&c1);
    mp_buf_free(&seg_body);
    mp_buf_free(&seg);
    return ok;
}

static void riff_chunk(MpBuf *out, const char *fourcc, const void *data, usize len) {
    mp_buf_put(out, fourcc, 4u);
    mp_buf_u32_le(out, (u32)len);
    mp_buf_put(out, data, len);
    if (len & 1u) mp_buf_u8(out, 0u);
}

static void pad20(MpBuf *out, const char *s) {
    char z[20];
    MemoryZero(z, sizeof(z));
    usize n = (usize)cstr_len(s);
    if (n > 19u) n = 19u;
    MemoryCopy(z, s, n);
    mp_buf_put(out, z, 20u);
}

b32 mp_fx_write_minimal_sf2(const char *path, const char *bank_name, f64 freq_hz) {
    MpBuf sfbk;
    MpBuf info_body;
    MpBuf sdta_body;
    MpBuf pdta_body;
    MpBuf pcm;
    MemoryZeroStruct(&sfbk);
    MemoryZeroStruct(&info_body);
    MemoryZeroStruct(&sdta_body);
    MemoryZeroStruct(&pdta_body);
    MemoryZeroStruct(&pcm);

    i32 sr = 44100;
    i32 n_samp = 256;
    for (i32 i = 0; i < n_samp; i++) {
        i32 v = (i32)(18000.0 * mp_fx_sin(6.283185307179586 * freq_hz * (f64)i / (f64)sr));
        mp_buf_u16_le(&pcm, (u16)(i16)v);
    }
    for (i32 i = 0; i < 46; i++) mp_buf_u16_le(&pcm, 0u);

    u8 ifil[4] = {2u, 0u, 1u, 0u};
    riff_chunk(&info_body, "ifil", ifil, sizeof(ifil));
    riff_chunk(&info_body, "isng", "EMU8000\0", 8u);
    {
        MpBuf inam;
        MemoryZeroStruct(&inam);
        mp_buf_cstr(&inam, bank_name);
        mp_buf_u8(&inam, 0u);
        riff_chunk(&info_body, "INAM", inam.data, inam.len);
        mp_buf_free(&inam);
    }
    riff_chunk(&info_body, "IENG", "FastC Test Author\0", 18u);
    riff_chunk(&info_body, "ICMT", "Compact test SoundFont bank\0", 27u);
    riff_chunk(&sdta_body, "smpl", pcm.data, pcm.len);

    {
        MpBuf phdr;
        MpBuf pbag;
        MpBuf pmod;
        MpBuf pgen;
        MpBuf inst;
        MpBuf ibag;
        MpBuf imod;
        MpBuf igen;
        MpBuf shdr;
        MemoryZeroStruct(&phdr);
        MemoryZeroStruct(&pbag);
        MemoryZeroStruct(&pmod);
        MemoryZeroStruct(&pgen);
        MemoryZeroStruct(&inst);
        MemoryZeroStruct(&ibag);
        MemoryZeroStruct(&imod);
        MemoryZeroStruct(&igen);
        MemoryZeroStruct(&shdr);

        pad20(&phdr, "Piano");
        mp_buf_u16_le(&phdr, 0u);
        mp_buf_u16_le(&phdr, 0u);
        mp_buf_u16_le(&phdr, 0u);
        mp_buf_u32_le(&phdr, 0u);
        mp_buf_u32_le(&phdr, 0u);
        mp_buf_u32_le(&phdr, 0u);
        pad20(&phdr, "EOP");
        mp_buf_u16_le(&phdr, 0u);
        mp_buf_u16_le(&phdr, 0u);
        mp_buf_u16_le(&phdr, 1u);
        mp_buf_u32_le(&phdr, 0u);
        mp_buf_u32_le(&phdr, 0u);
        mp_buf_u32_le(&phdr, 0u);

        mp_buf_u16_le(&pbag, 0u);
        mp_buf_u16_le(&pbag, 0u);
        mp_buf_u16_le(&pbag, 1u);
        mp_buf_u16_le(&pbag, 0u);
        mp_buf_u16_le(&pmod, 0u);
        mp_buf_u16_le(&pmod, 0u);
        mp_buf_u16_le(&pmod, 0u);
        mp_buf_u16_le(&pmod, 0u);
        mp_buf_u16_le(&pmod, 0u);
        mp_buf_u16_le(&pgen, 41u);
        mp_buf_u16_le(&pgen, 0u);
        mp_buf_u16_le(&pgen, 0u);
        mp_buf_u16_le(&pgen, 0u);

        pad20(&inst, "SineInst");
        mp_buf_u16_le(&inst, 0u);
        pad20(&inst, "EOI");
        mp_buf_u16_le(&inst, 1u);
        mp_buf_u16_le(&ibag, 0u);
        mp_buf_u16_le(&ibag, 0u);
        mp_buf_u16_le(&ibag, 2u);
        mp_buf_u16_le(&ibag, 0u);
        mp_buf_u16_le(&imod, 0u);
        mp_buf_u16_le(&imod, 0u);
        mp_buf_u16_le(&imod, 0u);
        mp_buf_u16_le(&imod, 0u);
        mp_buf_u16_le(&imod, 0u);
        mp_buf_u16_le(&igen, 54u);
        mp_buf_u16_le(&igen, 1u);
        mp_buf_u16_le(&igen, 53u);
        mp_buf_u16_le(&igen, 0u);
        mp_buf_u16_le(&igen, 0u);
        mp_buf_u16_le(&igen, 0u);

        pad20(&shdr, "Sine");
        mp_buf_u32_le(&shdr, 0u);
        mp_buf_u32_le(&shdr, (u32)n_samp);
        mp_buf_u32_le(&shdr, 0u);
        mp_buf_u32_le(&shdr, (u32)n_samp);
        mp_buf_u32_le(&shdr, (u32)sr);
        mp_buf_u8(&shdr, 69u);
        mp_buf_u8(&shdr, 0u);
        mp_buf_u16_le(&shdr, 0u);
        mp_buf_u16_le(&shdr, 1u);
        pad20(&shdr, "EOS");
        for (i32 i = 0; i < 26; i++) mp_buf_u8(&shdr, 0u);

        riff_chunk(&pdta_body, "phdr", phdr.data, phdr.len);
        riff_chunk(&pdta_body, "pbag", pbag.data, pbag.len);
        riff_chunk(&pdta_body, "pmod", pmod.data, pmod.len);
        riff_chunk(&pdta_body, "pgen", pgen.data, pgen.len);
        riff_chunk(&pdta_body, "inst", inst.data, inst.len);
        riff_chunk(&pdta_body, "ibag", ibag.data, ibag.len);
        riff_chunk(&pdta_body, "imod", imod.data, imod.len);
        riff_chunk(&pdta_body, "igen", igen.data, igen.len);
        riff_chunk(&pdta_body, "shdr", shdr.data, shdr.len);

        mp_buf_free(&phdr);
        mp_buf_free(&pbag);
        mp_buf_free(&pmod);
        mp_buf_free(&pgen);
        mp_buf_free(&inst);
        mp_buf_free(&ibag);
        mp_buf_free(&imod);
        mp_buf_free(&igen);
        mp_buf_free(&shdr);
    }

    mp_buf_cstr(&sfbk, "sfbk");
    {
        MpBuf tmp;
        MemoryZeroStruct(&tmp);
        mp_buf_cstr(&tmp, "INFO");
        mp_buf_put(&tmp, info_body.data, info_body.len);
        riff_chunk(&sfbk, "LIST", tmp.data, tmp.len);
        mp_buf_free(&tmp);
        MemoryZeroStruct(&tmp);
        mp_buf_cstr(&tmp, "sdta");
        mp_buf_put(&tmp, sdta_body.data, sdta_body.len);
        riff_chunk(&sfbk, "LIST", tmp.data, tmp.len);
        mp_buf_free(&tmp);
        MemoryZeroStruct(&tmp);
        mp_buf_cstr(&tmp, "pdta");
        mp_buf_put(&tmp, pdta_body.data, pdta_body.len);
        riff_chunk(&sfbk, "LIST", tmp.data, tmp.len);
        mp_buf_free(&tmp);
    }
    MpBuf out;
    MemoryZeroStruct(&out);
    mp_buf_cstr(&out, "RIFF");
    mp_buf_u32_le(&out, (u32)sfbk.len);
    mp_buf_put(&out, sfbk.data, sfbk.len);
    b32 ok = mp_write_file(path, out.data, out.len);
    mp_buf_free(&out);
    mp_buf_free(&sfbk);
    mp_buf_free(&info_body);
    mp_buf_free(&sdta_body);
    mp_buf_free(&pdta_body);
    mp_buf_free(&pcm);
    return ok;
}

b32 mp_fx_write_tiny_8k_wav(const char *path) {
    u32 n_samp = 24000u;
    u8 *pcm = (u8 *)os_mem_alloc(n_samp);
    if (!pcm) return 0;
    for (u32 i = 0; i + 1u < n_samp; i += 2u) {
        pcm[i] = 140u;
        pcm[i + 1u] = 116u;
    }
    b32 ok = write_wav_bytes(path, pcm, n_samp, 8000u, 1u, 8u);
    os_mem_free(pcm);
    return ok;
}

b32 mp_fx_write_edge_padded_wav(const char *path) {
    u32 sr = 48000u;
    u32 lead = sr * 3u / 2u;
    u32 tone = sr;
    u32 trail = sr * 3u / 2u;
    u32 frames = lead + tone + trail;
    usize bytes = (usize)frames * 2u;
    u8 *pcm = (u8 *)os_mem_alloc(bytes ? bytes : 1u);
    if (!pcm) return 0;
    MemoryZero(pcm, bytes);
    for (u32 i = 0; i < tone; i++) {
        i32 sv = (i32)(16000.0 * mp_fx_sin(6.283185307179586 * 440.0 * (f64)i / (f64)sr));
        put_u16_le_at(pcm + (usize)(lead + i) * 2u, (u16)(i16)sv);
    }
    b32 ok = write_wav_bytes(path, pcm, frames, sr, 1u, 16u);
    os_mem_free(pcm);
    return ok;
}
