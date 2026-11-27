#pragma once

#ifdef _MSC_VER
#pragma warning(disable: 4996) // Disable 'fopen' unsafe warnings
#endif

// mpeg_layer3_encoder.h
// MPEG-1 Layer III audio encoder, CBR, 32/44.1/48 kHz, mono/stereo.
//
// Usage:
//   mpeg_layer3_t * encoder = mpeg_layer3_init(44100, 2, 128);
//   while (have_audio) {
//       const uint8_t * mp3 = mpeg_layer3_encode(encoder, pcm, samples, &size);
//       fwrite(mp3, 1, size, fp);
//   }
//   const uint8_t * mp3 = mpeg_layer3_flush(encoder, &size);
//   fwrite(mp3, 1, size, fp);
//   mpeg_layer3_free(encoder);
//
// PCM input: planar float [ch0: N samples] [ch1: N samples]
// Output: raw MP3 frames (no ID3 tags)
//
// clang-format off
// Order matters: tables.h defines constants used by all other headers.
#include "mpeg_layer3_tables.h"
#include "mpeg_layer3_bitstream.h"
#include "mpeg_layer3_polyphase_filter.h"
#include "mpeg_layer3_huffman.h"
#include "mpeg_layer3_mdct.h"
#include "mpeg_layer3_psychoacoustic.h"
#include "mpeg_layer3_quantizer.h"
// clang-format on

#include <cstdlib>
#include <cstring>

// Encoder state.
struct mpeg_layer3_encoder {
  // Config
  int sample_rate;
  int channels;
  int bitrate_kbps;
  int sr_index; // 0=44100, 1=48000, 2=32000

  // Frame geometry
  int frame_samples;   // always 1152 for MPEG1 Layer III
  int slots_per_frame; // frame size in bytes (varies with padding)

  // Per channel state
  mpeg_layer3_filter filter[2];  // analysis filterbank
  float subband_previous[2][32][18]; // subband overlap memory
  float subband_current[2][32][18];  // current granule subbands
  mpeg_layer3_psy psychoacoustic;           // psychoacoustic model

  // Bit reservoir: tracks unused bits from previous frames that can be borrowed.
  int reservoir_size; // current reservoir size in bits
  int reservoir_max;  // max: 511 bytes * 8 = 4088 bits

  // Adaptive lowpass: MDCT line index above which coefficients are zeroed.
  // Saves bits at low bitrates by not encoding inaudible HF content.
  int lowpass_line;

  // PCM input buffer (accumulates until we have 1152 samples)
  float *pcm_buf; // interleaved buffer: [ch0_1152][ch1_1152]
  int pcm_fill;   // samples accumulated per channel

  // Output buffer (holds accumulated MP3 frames for one encode call)
  uint8_t *out_buf;
  int out_capacity;
  int out_written;

  // Scratch buffer for one frame (max ~1441 bytes at 320kbps/32kHz)
  uint8_t frame_buf[2048];

  // Main data scratch: written separately from header+sideinfo for reservoir
  uint8_t main_data_scratch[2048];

  // Pending frame: we delay output by one frame so we can write the next
  // frame's main_data overflow into the current frame's unused tail.
  // This is how the bit reservoir works.
  uint8_t pending_frame[2048];
  int pending_bytes;  // size of pending frame (0 = no pending frame)
  int pending_main_data_end; // byte offset where main_data ends in pending_frame

  // Padding state (for 44100 Hz which needs alternating padding)
  int pad_remainder;

  // VBR parameters
  int vbr_min_kbps;
  int vbr_max_kbps;
  float vbr_quality; // 0.0 to 1.0
  bool is_vbr;
};

// Initialize encoder.
static mpeg_layer3_encoder *mpeg_layer3_init(int sample_rate, int channels, int bitrate_kbps,
                             int vbr_max = 0, float vbr_qual = 0.5f) {
  mpeg_layer3_encoder *encoder = (mpeg_layer3_encoder *)calloc(1, sizeof(mpeg_layer3_encoder));
  if (!encoder) {
    return nullptr;
  }

  encoder->sample_rate = sample_rate;
  encoder->channels = channels;
  encoder->bitrate_kbps = bitrate_kbps;
  encoder->is_vbr = (vbr_max > 0);
  encoder->vbr_min_kbps = bitrate_kbps;
  encoder->vbr_max_kbps = vbr_max;
  encoder->vbr_quality = vbr_qual;
  encoder->frame_samples = 1152;

  // Determine sample rate index
  if (sample_rate == 44100) {
    encoder->sr_index = 0;
  } else if (sample_rate == 48000) {
    encoder->sr_index = 1;
  } else if (sample_rate == 32000) {
    encoder->sr_index = 2;
  } else {
    free(encoder);
    return nullptr;
  }

  // Init subsystems
  for (int ch = 0; ch < channels; ch++) {
    encoder->filter[ch].init();
  }
  memset(encoder->subband_previous, 0, sizeof(encoder->subband_previous));
  encoder->psychoacoustic.init();
  encoder->psychoacoustic.init_ath(encoder->sr_index, mpeg_layer3_sfb_long[encoder->sr_index], sample_rate);

  // Bit reservoir: max 511 bytes (9 bit field main_data_begin)
  encoder->reservoir_size = 0;
  encoder->reservoir_max = 511 * 8;

  // Adaptive lowpass: cut HF that wastes bits at low bitrates.
  // Cutoff per total bitrate in Hz. Higher bitrates preserve more bandwidth.
  {
    static const struct {
      int kbps;
      int hz;
    } lp_table[] = {{8, 2000},    {16, 3700},   {24, 3900},   {32, 5500},
                    {40, 7000},   {48, 7500},   {56, 10000},  {64, 11000},
                    {80, 13500},  {96, 15100},  {112, 15600}, {128, 17000},
                    {160, 17500}, {192, 18600}, {224, 19400}, {256, 19700},
                    {320, 20500}};

    static const int lp_count = (int)(sizeof(lp_table) / sizeof(lp_table[0]));

    // Find nearest bitrate in table
    int best = 0;
    int best_dist = 999;
    for (int i = 0; i < lp_count; i++) {
      int dist = abs(bitrate_kbps - lp_table[i].kbps);
      if (dist < best_dist) {
        best_dist = dist;
        best = i;
      }
    }
    float cutoff_hz = (float)lp_table[best].hz;

    // MDCT line corresponding to cutoff: 576 lines cover 0..samplerate/2
    float freq_per_line = (float)sample_rate / (2.0f * 576.0f);
    encoder->lowpass_line = (int)(cutoff_hz / freq_per_line);
    if (encoder->lowpass_line > 576) {
      encoder->lowpass_line = 576;
    }
  }

  // Allocate buffers
  encoder->pcm_buf = (float *)calloc(1152 * channels, sizeof(float));
  encoder->pcm_fill = 0;

  encoder->out_capacity = 2048;
  encoder->out_buf = (uint8_t *)malloc(encoder->out_capacity);
  encoder->out_written = 0;

  encoder->pad_remainder = 0;

  // No pending frame at start
  encoder->pending_bytes = 0;
  encoder->pending_main_data_end = 0;

  return encoder;
}

// Free encoder.
static void mpeg_layer3_free(mpeg_layer3_encoder *encoder) {
  if (!encoder) {
    return;
  }
  free(encoder->pcm_buf);
  free(encoder->out_buf);
  free(encoder);
}

// Compute padding for this frame (needed at 44100 Hz).
static int mpeg_layer3_get_padding(mpeg_layer3_encoder *encoder) {
  int dif = (144 * encoder->bitrate_kbps * 1000) % encoder->sample_rate;
  encoder->pad_remainder -= dif;
  if (encoder->pad_remainder < 0) {
    encoder->pad_remainder += encoder->sample_rate;
    return 1;
  }
  return 0;
}

// Encode one complete frame (1152 samples per channel).
// pcm: planar float [ch0: 1152 samples][ch1: 1152 samples]
// Returns number of bytes written to encoder->frame_buf.
static int mpeg_layer3_encode_frame(mpeg_layer3_encoder *encoder, const float *pcm) {
  int num_channels = encoder->channels;
  int padding = mpeg_layer3_get_padding(encoder);

  // DEBUG: Check if input PCM has data
  float pcm_sum = 0.0f;
  for (int i = 0; i < 1152 * num_channels; i++) {
    pcm_sum += fabsf(pcm[i]);
  }
  if (pcm_sum < 1.0f) {
    // Input is essentially silence - this is a bug!
    printf("WARNING: encode_frame got near-zero PCM input! sum=%.6f\n", pcm_sum);
  }

  // MS stereo decision is deferred until after MDCT energy analysis.
  // mode=1 (joint) allows switching M/S on or off per frame.
  // mode=0 (stereo) would force L/R always. mode=3 (mono).
  // Since MS is currently broken, we force mode=0 for safe L/R.
  int mode = (num_channels == 1) ? 3 : 0;
  int mode_ext = 0; // set after MDCT energy analysis

  if (encoder->is_vbr) {
    // ABSVBR: Adaptive Bit Allocation based on perceptual entropy
    float pe_total = encoder->psychoacoustic.pe;
    int target = encoder->vbr_min_kbps;
    if (pe_total > 1000.0f)
      target += 32;
    if (pe_total > 2000.0f)
      target += 64;
    if (pe_total > 3000.0f)
      target += 128;
    target = static_cast<int>(target * encoder->vbr_quality * 2.0f);
    if (target > encoder->vbr_max_kbps)
      target = encoder->vbr_max_kbps;
    if (target < encoder->vbr_min_kbps)
      target = encoder->vbr_min_kbps;

    static const int brTable[] = {32,  40,  48,  56,  64,  80,  96,
                                  112, 128, 160, 192, 224, 256, 320};
    int best_br = brTable[0];
    for (int i = 0; i < 14; i++) {
      if (brTable[i] <= target)
        best_br = brTable[i];
    }
    encoder->bitrate_kbps = best_br;
  }

  // Setup header
  mpeg_layer3_header hdr;
  hdr.bitrate_kbps = encoder->bitrate_kbps;
  hdr.samplerate = encoder->sample_rate;
  hdr.mode = mode;
  hdr.mode_ext = mode_ext;
  hdr.padding = padding;

  int frame_bytes = hdr.frame_bytes();
  int side_info_bytes = (num_channels == 1) ? 17 : 32;
  int main_data_bytes = frame_bytes - 4 - side_info_bytes;
  int main_data_bits = main_data_bytes * 8;

  // SFB tables for this sample rate
  const uint8_t *sfb_long = mpeg_layer3_sfb_long[encoder->sr_index];

  // Process 2 granules (each is 576 samples = 18 subband slots of 32 samples)
  mpeg_layer3_side_info si;
  memset(&si, 0, sizeof(si));

  // Cross-frame bit reservoir for variable bitrate allocation.
  // Unused bytes at the end of the previous frame can be borrowed by this
  // frame. The pending_frame holds the previous frame; its unused tail is the
  // reservoir.
  int resv_bytes = 0;
  if (encoder->pending_bytes > 0) {
    resv_bytes = encoder->pending_bytes - encoder->pending_main_data_end;
    if (resv_bytes < 0) {
      resv_bytes = 0;
    }
    if (resv_bytes > 511) {
      resv_bytes = 511;
    }
  }
  si.main_data_begin = resv_bytes;

  // Total main_data bits: this frame's area + reservoir from previous frame
  int total_md_bits = main_data_bits + resv_bytes * 8;

  // Phase 1: compute MDCT + psychoacoustic for ALL granules before bit allocation.
  // We need PE from both granules to weight the bit budget.
  float mdct_all[2][2][576]; // [granule][channel][576 MDCT lines]
  float saved_xmin[2][2][mpeg_layer3_PSY_SFB_MAX];
  float saved_pe[2] = {0.0f, 0.0f};

  // Accumulators for MS stereo decision
  float energy_mid = 0.0f;
  float energy_side = 0.0f;

  for (int gr = 0; gr < 2; gr++) {
    int pcm_offset = gr * 576;

    // filterbank + MDCT for all channels
    for (int ch = 0; ch < num_channels; ch++) {
      const float *ch_pcm = pcm + ch * 1152 + pcm_offset;
      float sb_out[32];
      for (int slot = 0; slot < 18; slot++) {
        encoder->filter[ch].process(ch_pcm + slot * 32, sb_out);
        for (int sb = 0; sb < 32; sb++) {
          encoder->subband_current[ch][sb][slot] = sb_out[sb];
        }
        // frequency inversion: negate odd subbands at odd time slots
        if (slot & 1) {
          for (int sb = 1; sb < 32; sb += 2) {
            encoder->subband_current[ch][sb][slot] = -encoder->subband_current[ch][sb][slot];
          }
        }
      }

      // Transient detection (Short blocks)
      float total_energy = 0.0f;
      for (int slot = 0; slot < 18; slot++) {
        for (int sb = 0; sb < 32; sb++) {
          float v = encoder->subband_current[ch][sb][slot];
          total_energy += v * v;
        }
      }

      int block_type = 0; // Forced to LONG_BLOCK for now
      // Short block quantization is missing in mpeg_layer3_quantizer.h.
      // If we enable short blocks here, the MDCT is short, but the bitstream
      // formats it as long, causing complete audio corruption.
      encoder->psychoacoustic.prev_energy[ch] = total_energy;

      si.gr[gr][ch].block_type = block_type;
      si.gr[gr][ch].mixed_block_flag = 0;

      mpeg_layer3_mdct_granule(encoder->subband_previous[ch], encoder->subband_current[ch], mdct_all[gr][ch],
                          block_type);
      memcpy(encoder->subband_previous[ch], encoder->subband_current[ch], sizeof(encoder->subband_current[ch]));
    }

    // MS stereo energy analysis (before transform, on L/R data).
    // Accumulate mid and side energy across both granules to decide
    // whether M/S coding is beneficial for this frame.
    // M/S wins when L and R are correlated (side energy is small).
    if (num_channels == 2) {
      for (int i = 0; i < encoder->lowpass_line && i < 576; i++) {
        float l = mdct_all[gr][0][i];
        float r = mdct_all[gr][1][i];
        float m = l + r;
        float s = l - r;
        energy_mid += m * m;
        energy_side += s * s;
      }
    }

    // DEBUG: print mdct max value for channel 0
    if (gr == 0) {
        static int debug_frame = 0;
        if (debug_frame < 5) {
            float mmax = 0.0f;
            for(int i=0; i<576; i++) {
                if(abs(mdct_all[gr][0][i]) > mmax) mmax = abs(mdct_all[gr][0][i]);
            }
            FILE* f = fopen(".data/debug_mdct.txt", "a");
            if (f) {
                fprintf(f, "DEBUG FRAME %d: MDCT MAX = %f\n", debug_frame, mmax);
                fclose(f);
            }
            debug_frame++;
        }
    }
  }

  // MS stereo decision: use M/S when channels are correlated enough
  // that the side channel is cheap to encode. M/S is beneficial for
  // highly correlated stereo signals. We use it unless side energy dominates,
  // which means the channels are very different (rare for music).
  bool use_ms = false;
  if (num_channels == 2) {
    // Force L/R stereo because M/S is buggy in the quantizer loop right now.
    // Wait for the author to fix the MS quantizer before enabling.
    use_ms = false;
    mode_ext = use_ms ? 2 : 0;
    hdr.mode_ext = mode_ext;
  }

  // Now apply M/S transform + lowpass + psychoacoustic for both granules
  for (int gr = 0; gr < 2; gr++) {
    // MS stereo transform
    if (use_ms) {
      static const float ms_scale = 0.7071067811865476f; // 1/sqrt(2)
      for (int i = 0; i < 576; i++) {
        float l = mdct_all[gr][0][i];
        float r = mdct_all[gr][1][i];
        mdct_all[gr][0][i] = (l + r) * ms_scale;
        mdct_all[gr][1][i] = (l - r) * ms_scale;
      }
    }

    // adaptive lowpass
    for (int ch = 0; ch < num_channels; ch++) {
      for (int i = encoder->lowpass_line; i < 576; i++) {
        mdct_all[gr][ch][i] = 0.0f;
      }
    }

    // psy: compute masking thresholds and perceptual entropy
    for (int ch = 0; ch < num_channels; ch++) {
      encoder->psychoacoustic.compute(mdct_all[gr][ch], sfb_long, encoder->sr_index, ch);
      memcpy(saved_xmin[gr][ch], encoder->psychoacoustic.xmin, sizeof(encoder->psychoacoustic.xmin));
      saved_pe[gr] += encoder->psychoacoustic.pe;
    }
  }

  // Phase 2: PE-weighted bit allocation + quantization.
  // Give more bits to granules with higher perceptual entropy (more complex
  // signal). We use the Perceptual Entropy to drive the bit reservoir. We weight the per-granule
  // budget proportionally to PE, clamped to avoid starving either granule.
  int gr_budget[2];
  float pe_sum = saved_pe[0] + saved_pe[1];
  if (pe_sum > 1e-6f) {
    float frac0 = saved_pe[0] / pe_sum;
    gr_budget[0] = (int)((float)total_md_bits * frac0);
    gr_budget[1] = total_md_bits - gr_budget[0];
    // clamp: neither granule gets less than 20% or more than 80%
    int lo = total_md_bits / 5;
    int hi = total_md_bits * 4 / 5;
    for (int gr = 0; gr < 2; gr++) {
      if (gr_budget[gr] < lo) {
        gr_budget[gr] = lo;
      }
      if (gr_budget[gr] > hi) {
        gr_budget[gr] = hi;
      }
    }
    // re-normalize after clamp
    int clamped_sum = gr_budget[0] + gr_budget[1];
    int bits_to_spread = total_md_bits - clamped_sum;
    gr_budget[0] += bits_to_spread / 2;
    gr_budget[1] += bits_to_spread - bits_to_spread / 2;
  } else {
    gr_budget[0] = total_md_bits / 2;
    gr_budget[1] = total_md_bits - gr_budget[0];
  }

  int ix[2][2][576];
  int total_bits_used = 0;
  int intra_resv = 0;

  for (int gr = 0; gr < 2; gr++) {
    int max_bits = gr_budget[gr] + intra_resv;

    // don't exceed remaining budget
    int remaining_bits = total_md_bits - total_bits_used;
    if (max_bits > remaining_bits) {
      max_bits = remaining_bits;
    }
    if (max_bits > 4095 * num_channels) {
      max_bits = 4095 * num_channels;
    }

    int bits_per_ch = max_bits / num_channels;

    // quantize each channel with psy thresholds
    int gr_bits_used = 0;
    for (int ch = 0; ch < num_channels; ch++) {
      int bits = mpeg_layer3_outer_loop(mdct_all[gr][ch], ix[gr][ch], si.gr[gr][ch],
                                   saved_xmin[gr][ch], bits_per_ch, sfb_long,
                                   encoder->sr_index, gr, si.scfsi[ch]);
      gr_bits_used += bits;
    }

    // intra-frame savings: unused bits carry to next granule
    intra_resv += gr_budget[gr] - gr_bits_used;
    if (intra_resv < 0) {
      intra_resv = 0;
    }
    total_bits_used += gr_bits_used;
  }

  // Write header + side_info to frame_buf
  mpeg_layer3_bitstream hdr_bs;
  hdr_bs.init(encoder->frame_buf, sizeof(encoder->frame_buf));
  hdr.write(hdr_bs);
  si.write(hdr_bs, num_channels);
  int hdr_si_bytes = (hdr_bs.total_bits() + 7) / 8;

  // Write main_data to md_scratch (separate buffer for reservoir assembly)
  mpeg_layer3_bitstream md_bs;
  md_bs.init(encoder->main_data_scratch, sizeof(encoder->main_data_scratch));

  for (int gr = 0; gr < 2; gr++) {
    for (int ch = 0; ch < num_channels; ch++) {
      const mpeg_layer3_granule_info &gi = si.gr[gr][ch];

      // Scalefactors
      mpeg_layer3_write_scalefactors(md_bs, gi, gr, num_channels, si.scfsi[ch]);

      // Huffman data: big_values region (3 regions for long blocks)
      int prev_end = 0;
      for (int r = 0; r < 3; r++) {
        int reg_end;
        if (r == 0) {
          int acc = 0;
          for (int s = 0; s <= gi.region0_count; s++) {
            acc += sfb_long[s];
          }
          reg_end = (acc < gi.big_values * 2) ? acc : gi.big_values * 2;
        } else if (r == 1) {
          int acc = 0;
          for (int s = 0; s <= gi.region0_count + gi.region1_count + 1; s++) {
            acc += sfb_long[s];
          }
          reg_end = (acc < gi.big_values * 2) ? acc : gi.big_values * 2;
        } else {
          reg_end = gi.big_values * 2;
        }

        int pairs = (reg_end - prev_end) / 2;
        for (int p = 0; p < pairs; p++) {
          int i = prev_end + p * 2;
          mpeg_layer3_write_pair(md_bs, gi.table_select[r], ix[gr][ch][i],
                            ix[gr][ch][i + 1]);
        }
        prev_end = reg_end;
      }

      // Count1 region
      int c1_start = gi.big_values * 2;
      int nz_end = 576 - mpeg_layer3_count_rzero(ix[gr][ch], 576) * 2;
      int c1_count = (nz_end - c1_start) / 4;
      mpeg_layer3_write_count1(md_bs, ix[gr][ch], c1_start, c1_count,
                          gi.count1table_select);
    }
  }
  int md_bytes = (md_bs.total_bits() + 7) / 8;

  // Assemble output: write overflow to pending frame, output it, save current
  // as pending.
  //
  // The first resv_bytes of main_data go into the previous frame's unused tail.
  // The rest goes into the current frame's main data area.
  // This is how the decoder's main_data_begin backpointer works.
  int output_bytes = 0;

  if (encoder->pending_bytes > 0) {
    // Write main_data overflow into pending frame's unused tail
    int overflow = (md_bytes < resv_bytes) ? md_bytes : resv_bytes;
    if (overflow > 0) {
      memcpy(encoder->pending_frame + encoder->pending_main_data_end, encoder->main_data_scratch,
             overflow);
    }

    // Grow out_buf if needed
    int need = encoder->out_written + encoder->pending_bytes + frame_bytes;
    if (need > encoder->out_capacity) {
      encoder->out_capacity = need * 2;
      encoder->out_buf = (uint8_t *)realloc(encoder->out_buf, encoder->out_capacity);
    }

    // Output the pending frame (now complete with overflow data)
    memcpy(encoder->out_buf + encoder->out_written, encoder->pending_frame,
           encoder->pending_bytes);
    encoder->out_written += encoder->pending_bytes;
    output_bytes = encoder->pending_bytes;
  }

  // Build current frame: header+sideinfo already in frame_buf, add main_data +
  // padding
  int md_in_frame = md_bytes - resv_bytes;
  if (md_in_frame < 0) {
    md_in_frame = 0;
  }
  int md_area = frame_bytes - hdr_si_bytes;

  // Copy the portion of main_data that goes in this frame
  if (md_in_frame > 0) {
    memcpy(encoder->frame_buf + hdr_si_bytes, encoder->main_data_scratch + resv_bytes,
           md_in_frame);
  }
  // Zero-pad the unused tail (this becomes reservoir for the next frame)
  if (md_in_frame < md_area) {
    memset(encoder->frame_buf + hdr_si_bytes + md_in_frame, 0,
           md_area - md_in_frame);
  }

  // Save current frame as pending (will be output when next frame is encoded)
  memcpy(encoder->pending_frame, encoder->frame_buf, frame_bytes);
  encoder->pending_bytes = frame_bytes;
  encoder->pending_main_data_end = hdr_si_bytes + md_in_frame;

  return output_bytes;
}

// Public API: encode PCM samples.
// audio: planar float [ch0: n_samples][ch1: n_samples]
// n_samples: number of samples per channel
// out_size: receives the total MP3 bytes produced
// Returns pointer to MP3 data (internal buffer, valid until next call).
static const uint8_t *mpeg_layer3_encode(mpeg_layer3_encoder *encoder, const float *audio,
                                    int n_samples, int *out_size) {
  *out_size = 0;
  int num_channels = encoder->channels;
  int consumed = 0;

  // NOTE: Do NOT reset out_written here! We accumulate frames across multiple encode() calls.
  // The out_written is only reset in flush() when we start a new encoding session.
  // REMOVED: encoder->out_written = 0;

  while (consumed < n_samples) {
    // Fill PCM buffer up to 1152 samples per channel
    int space = 1152 - encoder->pcm_fill;
    int avail = n_samples - consumed;
    int copy = (avail < space) ? avail : space;

    for (int ch = 0; ch < num_channels; ch++) {
      memcpy(encoder->pcm_buf + ch * 1152 + encoder->pcm_fill,
             audio + ch * n_samples + consumed, copy * sizeof(float));
    }
    encoder->pcm_fill += copy;
    consumed += copy;

    // When we have 1152 samples, encode a frame.
    // encode_frame handles writing to out_buf (including pending frame delay).
    if (encoder->pcm_fill == 1152) {
      // DEBUG
      {
        static int frame_dbg = 0;
        if (frame_dbg < 3) {
          FILE* f = fopen("debug_encoder_pcm.txt", "a");
          if (f) {
            fprintf(f, "=== ENCODING FRAME %d ===\n", frame_dbg);
            fprintf(f, "pcm_buf ch0 first 10: ");
            for (int i = 0; i < 10; i++) fprintf(f, "%.4f ", encoder->pcm_buf[i]);
            fprintf(f, "\n");
            if (num_channels > 1) {
              fprintf(f, "pcm_buf ch1 first 10: ");
              for (int i = 0; i < 10; i++) fprintf(f, "%.4f ", encoder->pcm_buf[1152 + i]);
              fprintf(f, "\n");
            }
            fclose(f);
          }
          frame_dbg++;
        }
      }
      mpeg_layer3_encode_frame(encoder, encoder->pcm_buf);
      encoder->pcm_fill = 0;
    }
  }

  *out_size = encoder->out_written;
  return encoder->out_buf;
}

// Flush remaining samples (zero pad to 1152, encode last frame).
// Also outputs the final pending frame from the bit reservoir delay.
static const uint8_t *mpeg_layer3_flush(mpeg_layer3_encoder *encoder, int *out_size) {
  *out_size = 0;
  encoder->out_written = 0;

  if (encoder->pcm_fill > 0) {
    // Zero pad to 1152
    int num_channels = encoder->channels;
    for (int ch = 0; ch < num_channels; ch++) {
      memset(encoder->pcm_buf + ch * 1152 + encoder->pcm_fill, 0,
             (1152 - encoder->pcm_fill) * sizeof(float));
    }
    encoder->pcm_fill = 1152;
    mpeg_layer3_encode_frame(encoder, encoder->pcm_buf);
    encoder->pcm_fill = 0;
  }

  // Output the final pending frame (delayed by one frame for reservoir)
  if (encoder->pending_bytes > 0) {
    int need = encoder->out_written + encoder->pending_bytes;
    if (need > encoder->out_capacity) {
      encoder->out_capacity = need * 2;
      encoder->out_buf = (uint8_t *)realloc(encoder->out_buf, encoder->out_capacity);
    }
    memcpy(encoder->out_buf + encoder->out_written, encoder->pending_frame,
           encoder->pending_bytes);
    encoder->out_written += encoder->pending_bytes;
    encoder->pending_bytes = 0;
  }

  *out_size = encoder->out_written;
  return encoder->out_buf;
}
