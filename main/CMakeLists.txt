idf_component_register(SRCS "main.c" "library.c" "manifest.c" "ogg_opus.c" "session.c" "store.c" "fetch.c" "http_range.c" "sync.c"
    "player.c" "ui.c" "push.c" "builtin.c"
    EMBED_FILES "assets/calming-rain.opus" "assets/calming-rain.jpg" "assets/calming-rain.preview.jpg"
                "assets/ocean-waves.opus" "assets/ocean-waves.jpg" "assets/ocean-waves.preview.jpg"
                "assets/crackling-fire.opus" "assets/crackling-fire.jpg" "assets/crackling-fire.preview.jpg"
                "assets/birds-in-forest.opus" "assets/birds-in-forest.jpg" "assets/birds-in-forest.preview.jpg"
    INCLUDE_DIRS "."
    REQUIRES yaykit_board lvgl__lvgl yaykit_app yaykit_key yaykit_link yaykit_ui yaykit_speak yaykit_tf yaykit_wifi
    PRIV_REQUIRES nvs_flash console esp_timer json mbedtls espressif__esp_new_jpeg)
# The shared font partition; the app's own full install writes it too. Found through yaykit_board, wherever the
# shared components are (this repository or the development kit).
idf_component_get_property(board_dir yaykit_board COMPONENT_DIR)
esptool_py_flash_to_partition(flash "fonts" "${board_dir}/fonts/cjk/yaykit_fonts.bin")
target_compile_definitions(${COMPONENT_LIB} PRIVATE APP_VERSION="${PROJECT_VER}")
