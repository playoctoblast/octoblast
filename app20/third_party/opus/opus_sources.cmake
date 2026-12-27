# app20/third_party/opus/opus_sources.cmake -- [v3-voice] the libopus 1.6.1 sources app20 builds (written for app20,
# not part of the tarball; the lists are the tarball's opus_sources.mk OPUS_SOURCES (core files only) + OPUS_SOURCES_FLOAT,
# celt_sources.mk CELT_SOURCES, silk_sources.mk SILK_SOURCES + SILK_SOURCES_FLOAT). Float build, no intrinsics, no DNN
# (DRED / OSCE / deep PLC off: their sources are not vendored), no custom modes. Defines the static target blt2_opus.
set(BLT2_OPUS_DIR ${CMAKE_CURRENT_LIST_DIR})
set(BLT2_OPUS_SOURCES
  ${BLT2_OPUS_DIR}/src/opus.c
  ${BLT2_OPUS_DIR}/src/opus_decoder.c
  ${BLT2_OPUS_DIR}/src/opus_encoder.c
  ${BLT2_OPUS_DIR}/src/extensions.c
  ${BLT2_OPUS_DIR}/src/repacketizer.c
  ${BLT2_OPUS_DIR}/src/analysis.c
  ${BLT2_OPUS_DIR}/src/mlp.c
  ${BLT2_OPUS_DIR}/src/mlp_data.c
  ${BLT2_OPUS_DIR}/celt/bands.c
  ${BLT2_OPUS_DIR}/celt/celt.c
  ${BLT2_OPUS_DIR}/celt/celt_encoder.c
  ${BLT2_OPUS_DIR}/celt/celt_decoder.c
  ${BLT2_OPUS_DIR}/celt/cwrs.c
  ${BLT2_OPUS_DIR}/celt/entcode.c
  ${BLT2_OPUS_DIR}/celt/entdec.c
  ${BLT2_OPUS_DIR}/celt/entenc.c
  ${BLT2_OPUS_DIR}/celt/kiss_fft.c
  ${BLT2_OPUS_DIR}/celt/laplace.c
  ${BLT2_OPUS_DIR}/celt/mathops.c
  ${BLT2_OPUS_DIR}/celt/mdct.c
  ${BLT2_OPUS_DIR}/celt/modes.c
  ${BLT2_OPUS_DIR}/celt/pitch.c
  ${BLT2_OPUS_DIR}/celt/celt_lpc.c
  ${BLT2_OPUS_DIR}/celt/quant_bands.c
  ${BLT2_OPUS_DIR}/celt/rate.c
  ${BLT2_OPUS_DIR}/celt/vq.c
  ${BLT2_OPUS_DIR}/silk/CNG.c
  ${BLT2_OPUS_DIR}/silk/code_signs.c
  ${BLT2_OPUS_DIR}/silk/init_decoder.c
  ${BLT2_OPUS_DIR}/silk/decode_core.c
  ${BLT2_OPUS_DIR}/silk/decode_frame.c
  ${BLT2_OPUS_DIR}/silk/decode_parameters.c
  ${BLT2_OPUS_DIR}/silk/decode_indices.c
  ${BLT2_OPUS_DIR}/silk/decode_pulses.c
  ${BLT2_OPUS_DIR}/silk/decoder_set_fs.c
  ${BLT2_OPUS_DIR}/silk/dec_API.c
  ${BLT2_OPUS_DIR}/silk/enc_API.c
  ${BLT2_OPUS_DIR}/silk/encode_indices.c
  ${BLT2_OPUS_DIR}/silk/encode_pulses.c
  ${BLT2_OPUS_DIR}/silk/gain_quant.c
  ${BLT2_OPUS_DIR}/silk/interpolate.c
  ${BLT2_OPUS_DIR}/silk/LP_variable_cutoff.c
  ${BLT2_OPUS_DIR}/silk/NLSF_decode.c
  ${BLT2_OPUS_DIR}/silk/NSQ.c
  ${BLT2_OPUS_DIR}/silk/NSQ_del_dec.c
  ${BLT2_OPUS_DIR}/silk/PLC.c
  ${BLT2_OPUS_DIR}/silk/shell_coder.c
  ${BLT2_OPUS_DIR}/silk/tables_gain.c
  ${BLT2_OPUS_DIR}/silk/tables_LTP.c
  ${BLT2_OPUS_DIR}/silk/tables_NLSF_CB_NB_MB.c
  ${BLT2_OPUS_DIR}/silk/tables_NLSF_CB_WB.c
  ${BLT2_OPUS_DIR}/silk/tables_other.c
  ${BLT2_OPUS_DIR}/silk/tables_pitch_lag.c
  ${BLT2_OPUS_DIR}/silk/tables_pulses_per_block.c
  ${BLT2_OPUS_DIR}/silk/VAD.c
  ${BLT2_OPUS_DIR}/silk/control_audio_bandwidth.c
  ${BLT2_OPUS_DIR}/silk/quant_LTP_gains.c
  ${BLT2_OPUS_DIR}/silk/VQ_WMat_EC.c
  ${BLT2_OPUS_DIR}/silk/HP_variable_cutoff.c
  ${BLT2_OPUS_DIR}/silk/NLSF_encode.c
  ${BLT2_OPUS_DIR}/silk/NLSF_VQ.c
  ${BLT2_OPUS_DIR}/silk/NLSF_unpack.c
  ${BLT2_OPUS_DIR}/silk/NLSF_del_dec_quant.c
  ${BLT2_OPUS_DIR}/silk/process_NLSFs.c
  ${BLT2_OPUS_DIR}/silk/stereo_LR_to_MS.c
  ${BLT2_OPUS_DIR}/silk/stereo_MS_to_LR.c
  ${BLT2_OPUS_DIR}/silk/check_control_input.c
  ${BLT2_OPUS_DIR}/silk/control_SNR.c
  ${BLT2_OPUS_DIR}/silk/init_encoder.c
  ${BLT2_OPUS_DIR}/silk/control_codec.c
  ${BLT2_OPUS_DIR}/silk/A2NLSF.c
  ${BLT2_OPUS_DIR}/silk/ana_filt_bank_1.c
  ${BLT2_OPUS_DIR}/silk/biquad_alt.c
  ${BLT2_OPUS_DIR}/silk/bwexpander_32.c
  ${BLT2_OPUS_DIR}/silk/bwexpander.c
  ${BLT2_OPUS_DIR}/silk/debug.c
  ${BLT2_OPUS_DIR}/silk/decode_pitch.c
  ${BLT2_OPUS_DIR}/silk/inner_prod_aligned.c
  ${BLT2_OPUS_DIR}/silk/lin2log.c
  ${BLT2_OPUS_DIR}/silk/log2lin.c
  ${BLT2_OPUS_DIR}/silk/LPC_analysis_filter.c
  ${BLT2_OPUS_DIR}/silk/LPC_inv_pred_gain.c
  ${BLT2_OPUS_DIR}/silk/table_LSF_cos.c
  ${BLT2_OPUS_DIR}/silk/NLSF2A.c
  ${BLT2_OPUS_DIR}/silk/NLSF_stabilize.c
  ${BLT2_OPUS_DIR}/silk/NLSF_VQ_weights_laroia.c
  ${BLT2_OPUS_DIR}/silk/pitch_est_tables.c
  ${BLT2_OPUS_DIR}/silk/resampler.c
  ${BLT2_OPUS_DIR}/silk/resampler_down2_3.c
  ${BLT2_OPUS_DIR}/silk/resampler_down2.c
  ${BLT2_OPUS_DIR}/silk/resampler_private_AR2.c
  ${BLT2_OPUS_DIR}/silk/resampler_private_down_FIR.c
  ${BLT2_OPUS_DIR}/silk/resampler_private_IIR_FIR.c
  ${BLT2_OPUS_DIR}/silk/resampler_private_up2_HQ.c
  ${BLT2_OPUS_DIR}/silk/resampler_rom.c
  ${BLT2_OPUS_DIR}/silk/sigm_Q15.c
  ${BLT2_OPUS_DIR}/silk/sort.c
  ${BLT2_OPUS_DIR}/silk/sum_sqr_shift.c
  ${BLT2_OPUS_DIR}/silk/stereo_decode_pred.c
  ${BLT2_OPUS_DIR}/silk/stereo_encode_pred.c
  ${BLT2_OPUS_DIR}/silk/stereo_find_predictor.c
  ${BLT2_OPUS_DIR}/silk/stereo_quant_pred.c
  ${BLT2_OPUS_DIR}/silk/LPC_fit.c
  ${BLT2_OPUS_DIR}/silk/float/apply_sine_window_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/corrMatrix_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/encode_frame_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/find_LPC_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/find_LTP_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/find_pitch_lags_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/find_pred_coefs_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/LPC_analysis_filter_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/LTP_analysis_filter_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/LTP_scale_ctrl_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/noise_shape_analysis_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/process_gains_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/regularize_correlations_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/residual_energy_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/warped_autocorrelation_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/wrappers_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/autocorrelation_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/burg_modified_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/bwexpander_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/energy_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/inner_product_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/k2a_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/LPC_inv_pred_gain_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/pitch_analysis_core_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/scale_copy_vector_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/scale_vector_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/schur_FLP.c
  ${BLT2_OPUS_DIR}/silk/float/sort_FLP.c
)
add_library(blt2_opus STATIC ${BLT2_OPUS_SOURCES})
target_include_directories(blt2_opus PUBLIC ${BLT2_OPUS_DIR}/include
                           PRIVATE ${BLT2_OPUS_DIR} ${BLT2_OPUS_DIR}/celt ${BLT2_OPUS_DIR}/silk ${BLT2_OPUS_DIR}/silk/float)
# the defines of the tarball's CMake build for this configuration (OPUS_BUILD, C99 variable-length arrays as its
# OPUS_VAR_ARRAYS default, hardening on, float debug off; PACKAGE_VERSION feeds opus_get_version_string())
target_compile_definitions(blt2_opus PRIVATE OPUS_BUILD VAR_ARRAYS ENABLE_HARDENING DISABLE_DEBUG_FLOAT HAVE_LRINTF HAVE_LRINT
                                            PACKAGE_VERSION="1.6.1")
set_target_properties(blt2_opus PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
  target_compile_options(blt2_opus PRIVATE -w)   # third-party code: its warnings are not ours
  # [v3-voice2] VS-7: Opus's hardening asserts (celt_fatal(__FILE__)) put the build machine's absolute source paths into
  # every binary that links blt2_opus; repo-relative names instead (app20/third_party/opus/celt/...), on every platform
  get_filename_component(BLT2_OPUS_REPO_ROOT "${BLT2_OPUS_DIR}/../../.." ABSOLUTE)
  target_compile_options(blt2_opus PRIVATE "-ffile-prefix-map=${BLT2_OPUS_REPO_ROOT}/=")
  find_library(BLT2_LIBM m)
  if(BLT2_LIBM)
    target_link_libraries(blt2_opus PRIVATE ${BLT2_LIBM})
  endif()
endif()
