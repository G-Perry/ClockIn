set(src_dirs
            BOARD)

set(include_dirs
            BOARD)

set(requires
            esp_hw_support
            esp_psram
            spi_flash)

idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS ${include_dirs} REQUIRES ${requires})

component_compile_options(-ffast-math -O3 -Wno-error=format -Wno-format)
