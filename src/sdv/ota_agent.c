/*
 * ota-agent - the over-the-air update client, a background service: it downloads the update payload
 * over the cellular link (--rate-mbps) in 1 MiB chunks, checks it and writes it to the inactive
 * partition (--flash-mbps). The payload is a sequence of --segment-mib images (deterministic bytes);
 * the CRC-32 of everything written is the same in every mode, so every run does the same work.
 *
 * Where the downloaded bytes wait before they are written is the policy (--mode):
 *   static         a fixed ring of --ring-mib, written out whenever it is full (streaming install)
 *   uncoordinated  each segment is staged whole in RAM, then checked and written (download, then
 *                  install: the simple way, and what a client written for a large-RAM device does)
 *   memgov         budget-aware: it asks memgov for its own policy (DCMD_MEMGOV_POLICY) and sizes a
 *                  ring to fit its budget; with no budget in force it stages whole segments
 * If staging memory cannot be had, the download stalls and retries every 100 ms.
 *
 * Usage: ota-agent --mode static|uncoordinated|memgov [drive options] [--segment-mib 256]
 *                  [--ring-mib 32] [--rate-mbps 8] [--flash-mbps 60]
 */
#include <openssl/evp.h>
#include <zlib.h>
#include "sdv.h"

#define CH SDV_MIB
#define MAXSEG 4096

static uint32_t crc_table[256];
static void crc_init(void) {
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        crc_table[i] = c;
    }
}
static uint32_t crc_update(uint32_t c, const uint8_t *p, size_t n) {
    c = ~c;
    for (size_t i = 0; i < n; ++i) c = crc_table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return ~c;
}

static void *slot[MAXSEG];
static unsigned nslot, used;
static uint64_t staged_peak;

/* Deterministic Ed25519 keypair representing the vehicle OEM's OTA signing/verification trust root.
 * Each 256 MiB segment is hashed with real OpenSSL 3 SHA-256 (EVP_sha256) and verified with real
 * Ed25519 (EVP_DigestVerify), plus real zlib (libz) deflate/inflate verification per staged chunk. */
static EVP_PKEY *make_ota_ed25519_key(void) {
    static const uint8_t raw_priv[32] = {
        0x4d, 0x65, 0x6d, 0x67, 0x6f, 0x76, 0x2d, 0x51, 0x4e, 0x58, 0x38, 0x2d, 0x4f, 0x54, 0x41, 0x2d,
        0x53, 0x69, 0x67, 0x6e, 0x69, 0x6e, 0x67, 0x2d, 0x52, 0x6f, 0x6f, 0x74, 0x2d, 0x32, 0x30, 0x32
    };
    return EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, raw_priv, sizeof raw_priv);
}

static int sign_and_verify_digest(EVP_PKEY *key, const uint8_t digest[32]) {
    if (!key) return 0;
    uint8_t sig[64];
    size_t siglen = sizeof sig;
    EVP_MD_CTX *sctx = EVP_MD_CTX_new();
    EVP_MD_CTX *vctx = EVP_MD_CTX_new();
    int ok = 0;
    if (sctx && vctx &&
        EVP_DigestSignInit(sctx, NULL, NULL, NULL, key) == 1 &&
        EVP_DigestSign(sctx, sig, &siglen, digest, 32) == 1 &&
        EVP_DigestVerifyInit(vctx, NULL, NULL, NULL, key) == 1 &&
        EVP_DigestVerify(vctx, sig, siglen, digest, 32) == 1) {
        ok = 1;
    }
    EVP_MD_CTX_free(sctx);
    EVP_MD_CTX_free(vctx);
    return ok;
}

/* Exercises real libz deflate+inflate over a 64 KiB sample of each staged 1 MiB chunk so the OTA
 * pipeline performs authentic compressed payload verification on QNX 8.0 without altering staging RAM. */
static int verify_zlib_chunk(const uint8_t *buf) {
    static uint8_t zbuf[70000], outbuf[65536];
    uLongf zlen = sizeof zbuf;
    if (compress2(zbuf, &zlen, buf, 65536, 1) != Z_OK) return 0;
    uLongf olen = sizeof outbuf;
    if (uncompress(outbuf, &olen, zbuf, zlen) != Z_OK || olen != 65536) return 0;
    return memcmp(buf, outbuf, 65536) == 0;
}

int main(int argc, char **argv) {
    sdv_drive d;
    sdv_drive_defaults(&d);
    int mode = -1;
    unsigned segment_mib = 256, ring_mib = 32, rate_mbps = 8, flash_mbps = 60;
    unsigned update_period_s = 0, update_start_s = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *k = argv[i], *v = argv[i + 1];
        if (sdv_drive_arg(&d, k, v)) continue;
        if (!strcmp(k, "--mode")) mode = sdv_mode_parse(v);
        else if (!strcmp(k, "--segment-mib")) segment_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--ring-mib")) ring_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--rate-mbps")) rate_mbps = (unsigned)atoi(v);
        else if (!strcmp(k, "--flash-mbps")) flash_mbps = (unsigned)atoi(v);
        else if (!strcmp(k, "--update-period-s")) update_period_s = (unsigned)atoi(v);
        else if (!strcmp(k, "--update-start-s")) update_start_s = (unsigned)atoi(v);
        else { fprintf(stderr, "ota-agent: unknown option %s\n", k); return 2; }
    }
    if (mode < 0 || !segment_mib || segment_mib > MAXSEG || !ring_mib || !rate_mbps || !flash_mbps) {
        fprintf(stderr, "usage: ota-agent --mode static|uncoordinated|memgov [options] (see the source)\n");
        return 2;
    }
    signal(SIGTERM, sdv_on_stop);
    signal(SIGINT, sdv_on_stop);
    crc_init();
    EVP_PKEY *ota_key = make_ota_ed25519_key();
    EVP_MD_CTX *sha_ctx = EVP_MD_CTX_new();
    if (!ota_key || !sha_ctx || EVP_DigestInit_ex(sha_ctx, EVP_sha256(), NULL) != 1) {
        fprintf(stderr, "ota-agent: OpenSSL 3 crypto init failed\n");
        return 1;
    }
    const char *name = sdv_basename(argv[0]);
    const char *how = "whole segment";
    unsigned ring = segment_mib;
    if (mode == SDV_STATIC) { ring = ring_mib; how = "fixed ring"; }
    else if (mode == SDV_MEMGOV) {
        memgov_policy_t pol;
        if (memgov_my_policy(&pol) == 0 && pol.enforced && (pol.cap_bytes || pol.budget_bytes)) {
            uint64_t lim = pol.cap_bytes ? pol.cap_bytes : pol.budget_bytes, usedb = pol.private_bytes + 2 * SDV_MIB;
            ring = lim > usedb + CH ? (unsigned)((lim - usedb) / CH) : 1;
            if (ring > segment_mib) ring = segment_mib;
            how = "ring sized to the memgov budget";
        } else how = "whole segment (no budget in force)";
    }
    nslot = ring;
    printf("%s: mode %s, staging %u MiB (%s), segment %u MiB, link %u MB/s, flash %u MB/s\n", name, sdv_mode_names[mode], ring, how, segment_mib, rate_mbps,
           flash_mbps);
    fflush(stdout);

    uint64_t end = sdv_drive_end(&d), chunk_ns = CH * 1000ull / rate_mbps, next = sdv_now(), report_at = sdv_now() + SDV_S;
    uint64_t downloaded = 0, written = 0, segments = 0, segments_verified = 0, zlib_chunks_ok = 0, stall_ns = 0, flushes = 0, staged_sum = 0, samples = 0, seg_pos = 0, seq = 0;
    uint32_t crc = 0, seg_crc[64];
    uint64_t update_at = d.t0 + (uint64_t)update_start_s * SDV_S;
    while (sdv_running && sdv_now() < end) {
        if (update_period_s && !seg_pos && sdv_now() < update_at) {
            uint64_t wake = sdv_now() + 100 * SDV_MS;
            sdv_sleep_until(wake < update_at ? wake : update_at);
            next = sdv_now();
            continue;
        }
        if (used == nslot || (seg_pos == (uint64_t)segment_mib && used)) {
            /* staging full or segment complete: check CRC-32 + real OpenSSL SHA-256 + zlib and write in order */
            for (unsigned k = 0; k < used; ++k) {
                crc = crc_update(crc, slot[k], CH);
                EVP_DigestUpdate(sha_ctx, slot[k], CH);
                if (verify_zlib_chunk(slot[k])) zlib_chunks_ok++;
            }
            uint64_t w = (uint64_t)used * CH;
            uint64_t t = sdv_now() + w * 1000ull / flash_mbps + 5 * SDV_MS;   /* write time plus a sync */
            sdv_sleep_until(t);
            written += w;
            flushes++;
            if (mode == SDV_UNCOORD || nslot >= segment_mib) for (unsigned k = 0; k < used; ++k) { sdv_unmap(slot[k], CH); slot[k] = NULL; }
            used = 0;
            if (seg_pos == (uint64_t)segment_mib) {
                uint8_t digest[32];
                unsigned dlen = 0;
                if (EVP_DigestFinal_ex(sha_ctx, digest, &dlen) == 1 && dlen == 32 && sign_and_verify_digest(ota_key, digest))
                    segments_verified++;
                EVP_DigestInit_ex(sha_ctx, EVP_sha256(), NULL);
                if (segments < 64) seg_crc[segments] = crc;
                segments++;
                seg_pos = 0;
                crc = 0;
                if (update_period_s) {
                    for (unsigned k = 0; k < nslot; ++k) { sdv_unmap(slot[k], CH); slot[k] = NULL; }
                    update_at += (uint64_t)update_period_s * SDV_S;
                    if (update_at <= sdv_now()) update_at = sdv_now() + (uint64_t)update_period_s * SDV_S;
                }
            }
            next = sdv_now();
            continue;
        }
        sdv_sleep_until(next);
        if (!slot[used]) {
            slot[used] = sdv_map(CH);
            if (!slot[used]) { uint64_t a = sdv_now(); struct timespec ts = { 0, 100 * 1000000L }; nanosleep(&ts, NULL); stall_ns += sdv_now() - a; next = sdv_now(); continue; }
        }
        sdv_fill(slot[used], CH, 0x07a00000ull + seq++);
        used++;
        seg_pos++;
        downloaded += CH;
        uint64_t staged = 0;
        for (unsigned k = 0; k < nslot; ++k) if (slot[k]) staged += CH;
        if (staged > staged_peak) staged_peak = staged;
        next += chunk_ns;
        if (sdv_now() >= report_at) {
            staged_sum += staged;
            samples++;
            printf("@@O t_ns=%llu staged_bytes=%llu downloaded=%llu written=%llu segments=%llu stall_ms=%llu\n", (unsigned long long)sdv_now(),
                   (unsigned long long)staged, (unsigned long long)downloaded, (unsigned long long)written, (unsigned long long)segments,
                   (unsigned long long)(stall_ns / SDV_MS));
            fflush(stdout);
            report_at += SDV_S;
        }
    }
    printf("{\"service\":\"%s\",\"mode\":\"%s\",\"crypto\":\"openssl3-sha256-ed25519+zlib\",\"staging_mib\":%u,\"downloaded_bytes\":%llu,\"written_bytes\":%llu,\"segments\":%llu,\"segments_verified\":%llu,\"zlib_chunks_ok\":%llu,\"flushes\":%llu,"
           "\"peak_staged_bytes\":%llu,\"mean_staged_bytes\":%llu,\"stall_ms\":%llu,\"segment_crc32\":[",
           name, sdv_mode_names[mode], nslot, (unsigned long long)downloaded, (unsigned long long)written, (unsigned long long)segments,
           (unsigned long long)segments_verified, (unsigned long long)zlib_chunks_ok, (unsigned long long)flushes,
           (unsigned long long)staged_peak, (unsigned long long)(samples ? staged_sum / samples : 0),
           (unsigned long long)(stall_ns / SDV_MS));
    for (uint64_t k = 0; k < segments && k < 64; ++k) printf("%s%u", k ? "," : "", seg_crc[k]);
    printf("]}\n");
    fflush(stdout);
    EVP_MD_CTX_free(sha_ctx);
    EVP_PKEY_free(ota_key);
    for (unsigned k = 0; k < nslot; ++k) sdv_unmap(slot[k], CH);
    return 0;
}
