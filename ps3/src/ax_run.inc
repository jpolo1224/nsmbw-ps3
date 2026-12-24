    // As many samples as asked for, as that many calls of ReadSample give them. That one writes seven numbers a sample and
    // reads them back for the next, some fifty cycles each time on a PS3; what is plain is done here in one go.
    void ReadRun(int16_t* out, uint32_t want) {
        uint32_t have = 0;
        while (have < want) {
            if (!m_pb || m_reads_stopped) { for (; have < want; have++) out[have] = 0; return; }
            uint32_t at = m_current, left = want - have, done = 0; int32_t y1 = m_yn1, y2 = m_yn2; uint32_t scale = m_pred_scale;
            if (m_end < 0x3ffffff0u && m_format == 0) {
                // sixteen nibbles belong together, the first two are their header. Up to two before the end nothing special happens
                while (left && (at & 15) >= 2 && at + 2 < m_end) {
                    uint32_t m = 16 - (at & 15); if (m > left) m = left; if (m > m_end - 2 - at) m = m_end - 2 - at;
                    const uint32_t from = (at >> 1) & ~7u; const uint8_t* const p = Frame(from); if (!p) break;
                    const int32_t c1 = m_pb->adpcm.coefs[(scale >> 4 & 7) * 2], c2 = m_pb->adpcm.coefs[(scale >> 4 & 7) * 2 + 1]; const int shift = scale & 15;
                    for (uint32_t k = at & 15, last = k + m; k < last; k++) {
                        const int32_t b = p[k >> 1], nibble = ((k & 1 ? b & 15 : b >> 4) ^ 8) - 8;
                        const int32_t v = ClampAdpcmS16(int32_t(uint32_t(nibble) << shift) + ((0x400 + c1 * y1 + c2 * y2) >> 11));
                        y2 = y1; y1 = v; out[have + done++] = int16_t(v);
                    }
                    at += m; left -= m;
                    if (!(at & 15)) { scale = ReadAram8(at >> 1) & 0x7f; at += 2; }
                }
            } else if (m_end < 0x1ffffff0u && (m_format == 0x0a || m_format == 0x19) && at < m_end) {
                uint32_t m = m_end - at; if (m > left) m = left;
                const int32_t c1 = m_pb->adpcm.coefs[(scale >> 4 & 7) * 2], c2 = m_pb->adpcm.coefs[(scale >> 4 & 7) * 2 + 1], gain = m_gain; const bool wide = m_format == 0x0a; const int shift = wide ? 11 : 0;
                for (uint32_t k = 0; k < m; k++) {
                    const uint32_t a = at + k;
                    const int32_t raw = wide ? int16_t(ReadAram8(a * 2) << 8 | ReadAram8(a * 2 + 1)) : int16_t(ReadAram8(a));
                    const int32_t v = int16_t(((gain * raw) >> shift) + ((c1 * y1) >> shift) + ((c2 * y2) >> shift));
                    y2 = y1; y1 = v; out[have + done++] = int16_t(v);
                }
                at += m;
            }
            if (!done) { out[have++] = ReadSample(); continue; }
            have += done; m_current = at; m_yn1 = int16_t(y1); m_yn2 = int16_t(y2); m_pred_scale = scale;
            m_pb->audio_addr.cur_addr_hi = uint16_t(at >> 16); m_pb->audio_addr.cur_addr_lo = uint16_t(at);
            m_pb->adpcm.yn1 = int16_t(y1); m_pb->adpcm.yn2 = int16_t(y2); m_pb->adpcm.pred_scale = uint16_t(scale);
        }
    }
    static const uint8_t* Frame(uint32_t from) {
        if (from & 0x10000000u) return MixResolveRange(0x10000000u | (from & uint32_t(Memory::kMem2Size - 1u)), 8);
        return MixResolveRange(from & 0x01ffffffu, 8);
    }
