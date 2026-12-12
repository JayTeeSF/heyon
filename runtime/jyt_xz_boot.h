// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_XZ_BOOT_H
#define JYT_XZ_BOOT_H

/* Self-contained C11 XZ v1.2.0 + LZMA2 (0x21) + CRC32/CRC64 + USTAR single-file
 * stream decoder used by bootstrap.c so `cc -O2 -std=c11 bootstrap.c -o bootstrap`
 * requires zero host xz/tar CLI tools and zero -llzma/-lz link dependencies. */

#include <stdbool.h>
#include <stdint.h>
#if !defined(JYT_DRIVER_WIN32_NOSDK) || !JYT_DRIVER_WIN32_NOSDK
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif
#include "jyt_sha256.h"

static uint32_t jyt_xz_crc32_tbl[256];
static uint64_t jyt_xz_crc64_tbl[256];
static bool jyt_xz_tables_ready = false;

static void jyt_xz_init_tables(void) {
  if (jyt_xz_tables_ready) return;
  for (uint32_t i = 0; i < 256U; i++) {
    uint32_t c32 = i;
    uint64_t c64 = (uint64_t)i;
    for (int k = 0; k < 8; k++) {
      c32 = (c32 & 1U) ? ((c32 >> 1) ^ 0xEDB88320U) : (c32 >> 1);
      c64 = (c64 & 1ULL) ? ((c64 >> 1) ^ 0xC96C5795D7870F42ULL) : (c64 >> 1);
    }
    jyt_xz_crc32_tbl[i] = c32;
    jyt_xz_crc64_tbl[i] = c64;
  }
  jyt_xz_tables_ready = true;
}

static uint32_t jyt_xz_crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
  for (size_t i = 0; i < len; i++) {
    crc = jyt_xz_crc32_tbl[(crc ^ buf[i]) & 0xFFU] ^ (crc >> 8);
  }
  return crc;
}

static uint32_t jyt_xz_crc32(const uint8_t *buf, size_t len) {
  return ~jyt_xz_crc32_update(0xFFFFFFFFU, buf, len);
}

static uint64_t jyt_xz_crc64_update(uint64_t crc, const uint8_t *buf, size_t len) {
  for (size_t i = 0; i < len; i++) {
    crc = jyt_xz_crc64_tbl[(crc ^ buf[i]) & 0xFFU] ^ (crc >> 8);
  }
  return crc;
}

static uint32_t jyt_xz_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t jyt_xz_le64(const uint8_t *p) {
  return (uint64_t)jyt_xz_le32(p) | ((uint64_t)jyt_xz_le32(p + 4) << 32);
}

static bool jyt_xz_read_vli(const uint8_t *in, size_t end, size_t *pos, uint64_t *val) {
  uint64_t acc = 0;
  for (unsigned i = 0; i < 9U; i++) {
    if (*pos >= end) return false;
    uint8_t b = in[(*pos)++];
    acc |= (uint64_t)(b & 0x7FU) << (i * 7U);
    if ((b & 0x80U) == 0) {
      *val = acc;
      return true;
    }
  }
  return false;
}

typedef struct {
  FILE *fp;
  JytSha256State sha;
  uint8_t hdr[512];
  size_t hdr_have;
  uint64_t file_size;
  uint64_t file_written;
  bool hdr_parsed;
  bool failed;
  char err[192];
} JytTarSink;

static bool jyt_tar_sink_feed(JytTarSink *s, const uint8_t *data, size_t len) {
  size_t off = 0;
  if (!s->hdr_parsed) {
    size_t take = 512U - s->hdr_have;
    if (take > len) take = len;
    memcpy(s->hdr + s->hdr_have, data, take);
    s->hdr_have += take;
    off += take;
    if (s->hdr_have < 512U) return true;
    if (memcmp(s->hdr + 257, "ustar", 5) != 0) {
      snprintf(s->err, sizeof(s->err), "invalid ustar magic in seed archive");
      s->failed = true;
      return false;
    }
    uint64_t sz = 0;
    for (size_t i = 124; i < 136 && s->hdr[i] != '\0' && s->hdr[i] != ' '; i++) {
      if (s->hdr[i] < '0' || s->hdr[i] > '7') {
        snprintf(s->err, sizeof(s->err), "invalid octal size in ustar header");
        s->failed = true;
        return false;
      }
      sz = (sz << 3) | (uint64_t)(s->hdr[i] - '0');
    }
    s->file_size = sz;
    s->hdr_parsed = true;
  }
  if (off < len && s->file_written < s->file_size) {
    uint64_t rem = s->file_size - s->file_written;
    size_t write_n = (size_t)((uint64_t)(len - off) < rem ? (uint64_t)(len - off) : rem);
    if (fwrite(data + off, 1U, write_n, s->fp) != write_n) {
      snprintf(s->err, sizeof(s->err), "failed writing extracted seed C file");
      s->failed = true;
      return false;
    }
    jyt_sha256_state_update(&s->sha, data + off, write_n);
    s->file_written += write_n;
  }
  return true;
}

typedef struct {
  const uint8_t *buf;
  size_t pos;
  size_t end;
  uint32_t range;
  uint32_t code;
  bool corrupted;
} JytLzmaRc;

static void jyt_lzma_rc_norm(JytLzmaRc *rc) {
  if (rc->range < 0x01000000U) {
    if (rc->pos >= rc->end) {
      rc->corrupted = true;
      return;
    }
    rc->range <<= 8;
    rc->code = (rc->code << 8) | (uint32_t)rc->buf[rc->pos++];
  }
}

static unsigned jyt_lzma_rc_bit(JytLzmaRc *rc, uint16_t *prob) {
  jyt_lzma_rc_norm(rc);
  uint32_t bound = (rc->range >> 11) * (uint32_t)(*prob);
  if (rc->code < bound) {
    rc->range = bound;
    *prob = (uint16_t)(*prob + ((2048U - *prob) >> 5));
    return 0U;
  }
  rc->range -= bound;
  rc->code -= bound;
  *prob = (uint16_t)(*prob - (*prob >> 5));
  return 1U;
}

static uint32_t jyt_lzma_rc_bittree(JytLzmaRc *rc, uint16_t *probs, unsigned bits) {
  uint32_t sym = 1U;
  for (unsigned i = 0; i < bits; i++) {
    sym = (sym << 1) | jyt_lzma_rc_bit(rc, &probs[sym]);
  }
  return sym - (1U << bits);
}

static uint32_t jyt_lzma_rc_rev_bittree(JytLzmaRc *rc, uint16_t *probs, unsigned bits) {
  uint32_t sym = 1U;
  uint32_t res = 0U;
  for (unsigned i = 0; i < bits; i++) {
    unsigned bit = jyt_lzma_rc_bit(rc, &probs[sym]);
    sym = (sym << 1) | bit;
    res |= bit << i;
  }
  return res;
}

static uint32_t jyt_lzma_decode_len(JytLzmaRc *rc, uint16_t *lp, unsigned pos_state) {
  if (jyt_lzma_rc_bit(rc, &lp[0]) == 0U) {
    return 2U + jyt_lzma_rc_bittree(rc, &lp[2U + (pos_state << 3)], 3U);
  }
  if (jyt_lzma_rc_bit(rc, &lp[1]) == 0U) {
    return 10U + jyt_lzma_rc_bittree(rc, &lp[130U + (pos_state << 3)], 3U);
  }
  return 18U + jyt_lzma_rc_bittree(rc, &lp[258U], 8U);
}

#define JYT_LZMA_PROBS_MAX (1847U + (768U << 4))

typedef struct {
  uint8_t *dict;
  uint32_t dict_size;
  uint32_t dict_pos;
  uint32_t dict_full;
  unsigned lc;
  unsigned lp;
  unsigned pb;
  unsigned state;
  uint32_t rep0, rep1, rep2, rep3;
  bool have_props;
  uint16_t probs[JYT_LZMA_PROBS_MAX];
} JytLzma2Dec;

static void jyt_lzma2_reset_probs(JytLzma2Dec *d) {
  size_t count = 1847U + ((size_t)768U << (d->lc + d->lp));
  for (size_t i = 0; i < count; i++) d->probs[i] = 1024U;
  d->state = 0U;
  d->rep0 = d->rep1 = d->rep2 = d->rep3 = 0U;
}

static bool jyt_lzma2_decode_chunk(JytLzma2Dec *d, const uint8_t *c_buf, size_t c_len, uint32_t u_len) {
  if (c_len < 5U || c_buf[0] != 0x00U) return false;
  JytLzmaRc rc = {
    .buf = c_buf, .pos = 5U, .end = c_len, .range = 0xFFFFFFFFU,
    .code = ((uint32_t)c_buf[1] << 24) | ((uint32_t)c_buf[2] << 16) | ((uint32_t)c_buf[3] << 8) | (uint32_t)c_buf[4],
    .corrupted = false
  };
  unsigned pb_mask = (1U << d->pb) - 1U;
  unsigned lp_mask = (1U << d->lp) - 1U;
  uint32_t produced = 0U;

  while (produced < u_len) {
    unsigned pos_state = d->dict_pos & pb_mask;
    if (jyt_lzma_rc_bit(&rc, &d->probs[(d->state << 4) + pos_state]) == 0U) {
      uint8_t prev_b = (d->dict_full > 0U) ? d->dict[(d->dict_pos == 0U ? d->dict_size : d->dict_pos) - 1U] : 0U;
      uint32_t lit_state = ((d->dict_pos & lp_mask) << d->lc) | ((uint32_t)prev_b >> (8U - d->lc));
      uint16_t *lit_p = &d->probs[1847U + 768U * lit_state];
      uint32_t sym = 1U;
      if (d->state >= 7U) {
        if (d->rep0 >= d->dict_full) return false;
        uint32_t m_idx = (d->dict_pos >= d->rep0 + 1U) ? (d->dict_pos - d->rep0 - 1U) : (d->dict_size - (d->rep0 + 1U - d->dict_pos));
        uint8_t match_b = d->dict[m_idx];
        do {
          unsigned match_bit = (match_b >> 7) & 1U;
          match_b <<= 1;
          unsigned bit = jyt_lzma_rc_bit(&rc, &lit_p[((1U + match_bit) << 8) + sym]);
          sym = (sym << 1) | bit;
          if (match_bit != bit) break;
        } while (sym < 0x100U);
      }
      while (sym < 0x100U) {
        sym = (sym << 1) | jyt_lzma_rc_bit(&rc, &lit_p[sym]);
      }
      d->dict[d->dict_pos++] = (uint8_t)(sym & 0xFFU);
      if (d->dict_pos == d->dict_size) d->dict_pos = 0U;
      if (d->dict_full < d->dict_size) d->dict_full++;
      produced++;
      d->state = (d->state < 4U) ? 0U : ((d->state < 10U) ? (d->state - 3U) : (d->state - 6U));
    } else {
      uint32_t mlen = 0U;
      if (jyt_lzma_rc_bit(&rc, &d->probs[192U + d->state]) == 1U) {
        if (jyt_lzma_rc_bit(&rc, &d->probs[204U + d->state]) == 0U) {
          if (jyt_lzma_rc_bit(&rc, &d->probs[240U + (d->state << 4) + pos_state]) == 0U) {
            if (d->rep0 >= d->dict_full) return false;
            d->state = (d->state < 7U) ? 9U : 11U;
            mlen = 1U;
          }
        } else {
          uint32_t dist;
          if (jyt_lzma_rc_bit(&rc, &d->probs[216U + d->state]) == 0U) {
            dist = d->rep1;
          } else {
            if (jyt_lzma_rc_bit(&rc, &d->probs[228U + d->state]) == 0U) {
              dist = d->rep2;
            } else {
              dist = d->rep3;
              d->rep3 = d->rep2;
            }
            d->rep2 = d->rep1;
          }
          d->rep1 = d->rep0;
          d->rep0 = dist;
        }
        if (mlen == 0U) {
          mlen = jyt_lzma_decode_len(&rc, &d->probs[1333U], pos_state);
          d->state = (d->state < 7U) ? 8U : 11U;
        }
      } else {
        d->rep3 = d->rep2;
        d->rep2 = d->rep1;
        d->rep1 = d->rep0;
        mlen = jyt_lzma_decode_len(&rc, &d->probs[819U], pos_state);
        d->state = (d->state < 7U) ? 7U : 10U;
        uint32_t l2p = (mlen - 2U < 4U) ? (mlen - 2U) : 3U;
        uint32_t pslot = jyt_lzma_rc_bittree(&rc, &d->probs[432U + (l2p << 6)], 6U);
        if (pslot >= 4U) {
          unsigned direct = (pslot >> 1) - 1U;
          uint32_t dist = (2U | (pslot & 1U)) << direct;
          if (pslot < 14U) {
            dist += jyt_lzma_rc_rev_bittree(&rc, &d->probs[687U + dist - pslot], direct);
          } else {
            for (unsigned i = 0; i < direct - 4U; i++) {
              jyt_lzma_rc_norm(&rc);
              rc.range >>= 1;
              rc.code -= rc.range;
              uint32_t t = 0U - (rc.code >> 31);
              rc.code += rc.range & t;
              dist += (1U - (t & 1U)) << (direct - 1U - i);
            }
            dist += jyt_lzma_rc_rev_bittree(&rc, &d->probs[803U], 4U);
          }
          d->rep0 = dist;
        } else {
          d->rep0 = pslot;
        }
      }
      if (d->rep0 >= d->dict_full || produced + mlen > u_len) return false;
      for (uint32_t k = 0; k < mlen; k++) {
        uint32_t src_i = (d->dict_pos >= d->rep0 + 1U) ? (d->dict_pos - d->rep0 - 1U) : (d->dict_size - (d->rep0 + 1U - d->dict_pos));
        uint8_t b = d->dict[src_i];
        d->dict[d->dict_pos++] = b;
        if (d->dict_pos == d->dict_size) d->dict_pos = 0U;
        if (d->dict_full < d->dict_size) d->dict_full++;
      }
      produced += mlen;
    }
    if (rc.corrupted) return false;
  }
  jyt_lzma_rc_norm(&rc);
  return !rc.corrupted && rc.pos == c_len && rc.code == 0U;
}

static bool jyt_xz_flush_dict_span(
    const uint8_t *dict, uint32_t dict_size, uint32_t start_pos, uint32_t len,
    uint8_t check_id, uint32_t *crc32_st, uint64_t *crc64_st, JytTarSink *sink) {
  uint32_t rem = len;
  uint32_t cur = start_pos;
  while (rem > 0U) {
    uint32_t span = dict_size - cur;
    if (span > rem) span = rem;
    if (check_id == 0x01U) *crc32_st = jyt_xz_crc32_update(*crc32_st, dict + cur, span);
    else if (check_id == 0x04U) *crc64_st = jyt_xz_crc64_update(*crc64_st, dict + cur, span);
    if (!jyt_tar_sink_feed(sink, dict + cur, span)) return false;
    cur += span;
    if (cur == dict_size) cur = 0U;
    rem -= span;
  }
  return true;
}

static bool jyt_xz_untar_to_file(
    const char *xz_path,
    const char *out_c_path,
    char out_xz_sha256[65],
    char out_c_sha256[65],
    uint64_t *out_c_bytes,
    char *err,
    size_t err_cap) {
  jyt_xz_init_tables();
  FILE *in_fp = fopen(xz_path, "rb");
  if (!in_fp) {
    snprintf(err, err_cap, "cannot open seed archive: %s", xz_path);
    return false;
  }
  if (fseek(in_fp, 0, SEEK_END) != 0) {
    fclose(in_fp);
    snprintf(err, err_cap, "cannot seek seed archive: %s", xz_path);
    return false;
  }
  long fsz = ftell(in_fp);
  if (fsz < 24L || fseek(in_fp, 0, SEEK_SET) != 0) {
    fclose(in_fp);
    snprintf(err, err_cap, "invalid seed archive size: %s", xz_path);
    return false;
  }
  size_t in_len = (size_t)fsz;
  uint8_t *in = (uint8_t *)malloc(in_len);
  if (!in || fread(in, 1U, in_len, in_fp) != in_len) {
    fclose(in_fp);
    free(in);
    snprintf(err, err_cap, "failed reading seed archive: %s", xz_path);
    return false;
  }
  fclose(in_fp);
  if (out_xz_sha256) jyt_sha256_data_hex(in, in_len, out_xz_sha256);

  JytTarSink sink;
  memset(&sink, 0, sizeof(sink));
  jyt_sha256_state_init(&sink.sha);
  sink.fp = fopen(out_c_path, "wb");
  if (!sink.fp) {
    free(in);
    snprintf(err, err_cap, "cannot open output C file: %s", out_c_path);
    return false;
  }

  JytLzma2Dec *dec = (JytLzma2Dec *)calloc(1U, sizeof(JytLzma2Dec));
  uint64_t *rec_unpadded = NULL;
  uint64_t *rec_uncomp = NULL;
  size_t rec_cap = 0U;
  bool ok = false;
  if (!dec) {
    snprintf(err, err_cap, "out of memory allocating LZMA2 state");
    goto cleanup;
  }

  size_t pos = 0U;
  bool decoded_stream = false;
  while (pos < in_len) {
    while (pos < in_len && in[pos] == 0x00U) {
      if (in_len - pos < 4U || in[pos + 1] != 0 || in[pos + 2] != 0 || in[pos + 3] != 0) {
        snprintf(err, err_cap, "invalid XZ stream padding");
        goto cleanup;
      }
      pos += 4U;
    }
    if (pos == in_len && decoded_stream) break;
    if (in_len - pos < 24U ||
        in[pos] != 0xFDU || in[pos + 1] != '7' || in[pos + 2] != 'z' ||
        in[pos + 3] != 'X' || in[pos + 4] != 'Z' || in[pos + 5] != 0x00U) {
      snprintf(err, err_cap, "invalid XZ header magic in %s", xz_path);
      goto cleanup;
    }
    uint8_t sf0 = in[pos + 6], sf1 = in[pos + 7];
    if (sf0 != 0U || (sf1 != 0x00U && sf1 != 0x01U && sf1 != 0x04U)) {
      snprintf(err, err_cap, "unsupported XZ check ID 0x%02x in %s", sf1, xz_path);
      goto cleanup;
    }
    if (jyt_xz_crc32(in + pos + 6, 2U) != jyt_xz_le32(in + pos + 8)) {
      snprintf(err, err_cap, "XZ stream header CRC32 mismatch");
      goto cleanup;
    }
    size_t check_sz = (sf1 == 0x01U) ? 4U : ((sf1 == 0x04U) ? 8U : 0U);
    pos += 12U;

    size_t rec_n = 0U;
    while (pos < in_len && in[pos] != 0x00U) {
      size_t bh_sz = ((size_t)in[pos] + 1U) * 4U;
      if (bh_sz < 8U || bh_sz > 1024U || in_len - pos < bh_sz) {
        snprintf(err, err_cap, "truncated XZ block header");
        goto cleanup;
      }
      if (jyt_xz_crc32(in + pos, bh_sz - 4U) != jyt_xz_le32(in + pos + bh_sz - 4U)) {
        snprintf(err, err_cap, "XZ block header CRC32 mismatch");
        goto cleanup;
      }
      uint8_t bf = in[pos + 1];
      if ((bf & 0x3FU) != 0U) {
        snprintf(err, err_cap, "unsupported multi-filter XZ block (flags=0x%02x)", bf);
        goto cleanup;
      }
      size_t bp = pos + 2U;
      size_t bh_end = pos + bh_sz - 4U;
      uint64_t opt_csize = 0, opt_usize = 0, fid = 0, plen = 0;
      if ((bf & 0x40U) && !jyt_xz_read_vli(in, bh_end, &bp, &opt_csize)) { snprintf(err, err_cap, "bad block csize"); goto cleanup; }
      if ((bf & 0x80U) && !jyt_xz_read_vli(in, bh_end, &bp, &opt_usize)) { snprintf(err, err_cap, "bad block usize"); goto cleanup; }
      if (!jyt_xz_read_vli(in, bh_end, &bp, &fid) || !jyt_xz_read_vli(in, bh_end, &bp, &plen) ||
          fid != 0x21ULL || plen != 1ULL || bp >= bh_end) {
        snprintf(err, err_cap, "expected LZMA2 filter (0x21)");
        goto cleanup;
      }
      uint8_t dprop = in[bp++];
      if (dprop > 40U) { snprintf(err, err_cap, "invalid LZMA2 dict prop"); goto cleanup; }
      while (bp < bh_end) {
        if (in[bp++] != 0U) { snprintf(err, err_cap, "non-zero XZ block header padding"); goto cleanup; }
      }
      uint32_t need_dict = (dprop == 40U) ? 0xFFFFFFFFU : ((uint32_t)(2U | (dprop & 1U)) << (dprop / 2U + 11U));
      if (need_dict > 134217728U) {
        snprintf(err, err_cap, "LZMA2 dictionary exceeds 128 MiB cap (%u)", need_dict);
        goto cleanup;
      }
      if (need_dict > dec->dict_size) {
        free(dec->dict);
        dec->dict = (uint8_t *)malloc(need_dict);
        if (!dec->dict) { snprintf(err, err_cap, "out of memory allocating %u B LZMA2 dict", need_dict); goto cleanup; }
        dec->dict_size = need_dict;
      }
      dec->dict_pos = 0U;
      dec->dict_full = 0U;
      dec->have_props = false;

      pos += bh_sz;
      size_t comp_start = pos;
      uint64_t blk_u = 0ULL;
      uint32_t crc32_st = 0xFFFFFFFFU;
      uint64_t crc64_st = 0xFFFFFFFFFFFFFFFFULL;

      for (;;) {
        if (pos >= in_len) { snprintf(err, err_cap, "truncated LZMA2 stream"); goto cleanup; }
        uint8_t ctrl = in[pos++];
        if (ctrl == 0x00U) break;
        if (ctrl == 0x01U || ctrl == 0x02U) {
          if (ctrl == 0x01U) { dec->dict_pos = 0U; dec->dict_full = 0U; }
          if (in_len - pos < 2U) { snprintf(err, err_cap, "truncated LZMA2 uncompressed header"); goto cleanup; }
          uint32_t u_len = (((uint32_t)in[pos] << 8) | (uint32_t)in[pos + 1]) + 1U;
          pos += 2U;
          if (in_len - pos < u_len) { snprintf(err, err_cap, "truncated LZMA2 uncompressed payload"); goto cleanup; }
          uint32_t start_pos = dec->dict_pos;
          for (uint32_t i = 0; i < u_len; i++) {
            dec->dict[dec->dict_pos++] = in[pos + i];
            if (dec->dict_pos == dec->dict_size) dec->dict_pos = 0U;
            if (dec->dict_full < dec->dict_size) dec->dict_full++;
          }
          pos += u_len;
          if (!jyt_xz_flush_dict_span(dec->dict, dec->dict_size, start_pos, u_len, sf1, &crc32_st, &crc64_st, &sink)) {
            snprintf(err, err_cap, "%s", sink.err);
            goto cleanup;
          }
          blk_u += u_len;
        } else if (ctrl >= 0x80U) {
          if (in_len - pos < 4U) { snprintf(err, err_cap, "truncated LZMA2 chunk header"); goto cleanup; }
          uint32_t u_len = (((uint32_t)(ctrl & 0x1FU) << 16) | ((uint32_t)in[pos] << 8) | (uint32_t)in[pos + 1]) + 1U;
          uint32_t c_len = (((uint32_t)in[pos + 2] << 8) | (uint32_t)in[pos + 3]) + 1U;
          pos += 4U;
          unsigned mode = (ctrl >> 5) & 3U;
          if (mode == 3U) { dec->dict_pos = 0U; dec->dict_full = 0U; }
          if (mode >= 2U) {
            if (pos >= in_len || in[pos] >= 225U) { snprintf(err, err_cap, "invalid LZMA properties byte"); goto cleanup; }
            unsigned pr = in[pos++];
            dec->lc = pr % 9U;
            pr /= 9U;
            dec->lp = pr % 5U;
            dec->pb = pr / 5U;
            if (dec->lc + dec->lp > 4U) { snprintf(err, err_cap, "unsupported lc+lp > 4"); goto cleanup; }
            dec->have_props = true;
          } else if (!dec->have_props) {
            snprintf(err, err_cap, "LZMA2 chunk missing initial properties");
            goto cleanup;
          }
          if (mode >= 1U) jyt_lzma2_reset_probs(dec);
          if (in_len - pos < c_len) { snprintf(err, err_cap, "truncated LZMA2 compressed payload"); goto cleanup; }
          uint32_t start_pos = dec->dict_pos;
          if (!jyt_lzma2_decode_chunk(dec, in + pos, c_len, u_len)) {
            snprintf(err, err_cap, "corrupt LZMA2 compressed chunk");
            goto cleanup;
          }
          pos += c_len;
          if (!jyt_xz_flush_dict_span(dec->dict, dec->dict_size, start_pos, u_len, sf1, &crc32_st, &crc64_st, &sink)) {
            snprintf(err, err_cap, "%s", sink.err);
            goto cleanup;
          }
          blk_u += u_len;
        } else {
          snprintf(err, err_cap, "invalid LZMA2 control byte 0x%02x", ctrl);
          goto cleanup;
        }
      }

      size_t comp_len = pos - comp_start;
      if (((bf & 0x40U) && comp_len != opt_csize) || ((bf & 0x80U) && blk_u != opt_usize)) {
        snprintf(err, err_cap, "XZ block size header mismatch");
        goto cleanup;
      }
      size_t pad = (4U - (comp_len & 3U)) & 3U;
      if (in_len - pos < pad + check_sz) { snprintf(err, err_cap, "truncated XZ block trailer"); goto cleanup; }
      for (size_t p = 0; p < pad; p++) {
        if (in[pos++] != 0U) { snprintf(err, err_cap, "non-zero XZ block padding"); goto cleanup; }
      }
      if (sf1 == 0x01U && (~crc32_st) != jyt_xz_le32(in + pos)) {
        snprintf(err, err_cap, "XZ block CRC32 mismatch");
        goto cleanup;
      }
      if (sf1 == 0x04U && (~crc64_st) != jyt_xz_le64(in + pos)) {
        snprintf(err, err_cap, "XZ block CRC64 mismatch");
        goto cleanup;
      }
      pos += check_sz;

      if (rec_n == rec_cap) {
        size_t ncap = rec_cap ? rec_cap * 2U : 16U;
        uint64_t *nu = (uint64_t *)realloc(rec_unpadded, ncap * sizeof(uint64_t));
        uint64_t *nc = (uint64_t *)realloc(rec_uncomp, ncap * sizeof(uint64_t));
        if (!nu || !nc) { free(nu); free(nc); snprintf(err, err_cap, "out of memory in XZ index"); goto cleanup; }
        rec_unpadded = nu;
        rec_uncomp = nc;
        rec_cap = ncap;
      }
      rec_unpadded[rec_n] = (uint64_t)bh_sz + (uint64_t)comp_len + (uint64_t)check_sz;
      rec_uncomp[rec_n] = blk_u;
      rec_n++;
    }

    size_t idx_start = pos;
    if (pos >= in_len || in[pos++] != 0x00U) { snprintf(err, err_cap, "missing XZ index"); goto cleanup; }
    uint64_t idx_recs = 0;
    if (!jyt_xz_read_vli(in, in_len, &pos, &idx_recs) || idx_recs != rec_n) {
      snprintf(err, err_cap, "XZ index record count mismatch");
      goto cleanup;
    }
    for (size_t r = 0; r < rec_n; r++) {
      uint64_t up = 0, uc = 0;
      if (!jyt_xz_read_vli(in, in_len, &pos, &up) || !jyt_xz_read_vli(in, in_len, &pos, &uc) ||
          up != rec_unpadded[r] || uc != rec_uncomp[r]) {
        snprintf(err, err_cap, "XZ index record %zu mismatch", r);
        goto cleanup;
      }
    }
    size_t idx_pad = (4U - ((pos - idx_start) & 3U)) & 3U;
    if (in_len - pos < idx_pad + 16U) { snprintf(err, err_cap, "truncated XZ index/footer"); goto cleanup; }
    for (size_t p = 0; p < idx_pad; p++) {
      if (in[pos++] != 0U) { snprintf(err, err_cap, "non-zero XZ index padding"); goto cleanup; }
    }
    if (jyt_xz_crc32(in + idx_start, pos - idx_start) != jyt_xz_le32(in + pos)) {
      snprintf(err, err_cap, "XZ index CRC32 mismatch");
      goto cleanup;
    }
    pos += 4U;
    size_t idx_total = pos - idx_start;
    uint32_t ftr_crc = jyt_xz_le32(in + pos);
    uint32_t bwd = jyt_xz_le32(in + pos + 4U);
    if (in[pos + 10U] != 'Y' || in[pos + 11U] != 'Z' ||
        jyt_xz_crc32(in + pos + 4U, 6U) != ftr_crc ||
        in[pos + 8U] != sf0 || in[pos + 9U] != sf1 ||
        ((size_t)bwd + 1U) * 4U != idx_total) {
      snprintf(err, err_cap, "invalid XZ stream footer");
      goto cleanup;
    }
    pos += 12U;
    decoded_stream = true;
  }

  if (!decoded_stream || !sink.hdr_parsed || sink.file_written != sink.file_size) {
    snprintf(err, err_cap, "incomplete USTAR payload in %s", xz_path);
    goto cleanup;
  }
  if (fflush(sink.fp) != 0) {
    snprintf(err, err_cap, "flush failed on %s", out_c_path);
    goto cleanup;
  }
  if (out_c_sha256) {
    uint8_t digest[32];
    jyt_sha256_state_final(&sink.sha, digest);
    jyt_sha256_digest_to_hex(digest, out_c_sha256);
  }
  if (out_c_bytes) *out_c_bytes = sink.file_written;
  ok = true;

cleanup:
  if (sink.fp) fclose(sink.fp);
  if (!ok) remove(out_c_path);
  if (dec) {
    free(dec->dict);
    free(dec);
  }
  free(rec_unpadded);
  free(rec_uncomp);
  free(in);
  return ok;
}

#endif /* JYT_XZ_BOOT_H */
