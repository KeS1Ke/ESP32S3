idf_component_register(SRCS "src/media.c" "src/media_title.c" "src/media_catalog.c"
                            "src/media_controls.c" "src/media_command_queue.c" "src/media_audio_policy.c"
                            "src/audio_out.c" "src/audio_input.c" "src/audio_dec.c" "src/audio_codecs_impl.c"
                            "src/picture.c" "src/video.c" "src/text_draw.c"
                            "src/capture.c" "src/camera_control.c"
                            "third_party/tjpgd/tjpgd.c" "third_party/pngle/pngle.c"
                            "third_party/pngle/miniz.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src" "third_party" "third_party/tjpgd"
                                         "third_party/pngle" "third_party/font"
                       REQUIRES esp_driver_i2c camera
                       PRIV_REQUIRES esp_driver_i2s esp_driver_gpio esp_timer esp_psram board
                                     espressif__esp32-camera espressif__esp_codec_dev
                       EMBED_FILES "third_party/font/jp16.bin")

# miniz.c is compiled here on purpose: pngle.c only takes miniz's declarations
# (its miniz.h defines MINIZ_HEADER_FILE_ONLY), so without this object the linker
# silently binds tinfl_decompress/mz_crc32 to the ESP32-S3 mask ROM. That ROM
# build is miniz 1.15 while the bundled source is v1.15 -- two separate copies,
# the ROM one inside the chip that cannot be inspected or fixed.
#
# esp32s3.rom.ld defines those names with plain assignments (not PROVIDE), and an
# absolute linker-script symbol beats an object-file definition: compiling miniz.c
# alone changes nothing, it just gets dropped. Rename the colliding symbols, in
# both translation units, so pngle ends up on the bundled decoder.
set(S3_MEDIA_MINIZ_RENAME
    tinfl_decompress=s3media_tinfl_decompress
    tinfl_decompress_mem_to_callback=s3media_tinfl_decompress_mem_to_callback
    tinfl_decompress_mem_to_heap=s3media_tinfl_decompress_mem_to_heap
    tinfl_decompress_mem_to_mem=s3media_tinfl_decompress_mem_to_mem
    mz_crc32=s3media_mz_crc32
    mz_adler32=s3media_mz_adler32)
set_source_files_properties(third_party/pngle/miniz.c third_party/pngle/pngle.c
                            PROPERTIES COMPILE_DEFINITIONS "${S3_MEDIA_MINIZ_RENAME}")

# sdkconfig.defaults already selects -O2. Keep the decoders at -O2 when a
# developer selects a debug optimization level. Third-party sources use -w
# because IDF builds with -Werror.
set_source_files_properties(third_party/tjpgd/tjpgd.c third_party/pngle/pngle.c
                            third_party/pngle/miniz.c
                            PROPERTIES COMPILE_OPTIONS "-w;-O2")
set_source_files_properties(src/picture.c PROPERTIES COMPILE_OPTIONS "-O2")
# minimp3/dr_flac implementations live in audio_codecs_impl.c, so only that third-party
# translation unit suppresses warnings while audio_dec.c compiles with full warnings.
set_source_files_properties(src/audio_codecs_impl.c PROPERTIES COMPILE_OPTIONS "-w;-O2")
set_source_files_properties(src/audio_dec.c PROPERTIES COMPILE_OPTIONS "-O2")
# PCM resampling and glyph rasterization also run per sample/pixel. Keep debug
# information, but give these hot paths the same optimization as the decoders.
set_source_files_properties(src/audio_out.c src/text_draw.c PROPERTIES COMPILE_OPTIONS "-O2")
