set(src_dirs
            BOARD
            IIC
            SPI
            XL9555
            LCD)

set(include_dirs
            BOARD
            IIC
            SPI
            XL9555
            LCD)

set(requires
            driver
            esp_hw_support
            esp_psram
            spi_flash)

idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS ${include_dirs} REQUIRES ${requires})

component_compile_options(-ffast-math -O3 -Wno-error=format -Wno-format)
