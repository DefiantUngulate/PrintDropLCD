import os
import sys

Import("env")

board_config = env.BoardConfig()

# --- 1. Partition Table Selection ---
flash_size = env.GetProjectOption(
    "board_upload.flash_size",
    board_config.get("upload.flash_size", ""),
)

partition_tables = {
    "4MB": "partitions_printdrop_4MB.csv",
    "8MB": "partitions_printdrop_8MB.csv",
    "16MB": "partitions_printdrop_16MB.csv",
    "32MB": "partitions_printdrop_32MB.csv",
}

if flash_size in partition_tables:
		csv_path = os.path.join(env.subst("$PROJECT_DIR"), partition_tables[flash_size])
		if not os.path.isfile(csv_path):
				sys.stderr.write(f"Error: Partition table file not found: {csv_path}\n")
				env.Exit(1)
		board_config.update("build.partitions", csv_path)
		sys.stdout.write(
				f"Selected flash size '{flash_size}'. CSV file '{partition_tables[flash_size]}'.\n"
    )
else:
    sys.stderr.write(
        f"Error: Unsupported flash size '{flash_size}'. "
        f"Supported sizes: {', '.join(partition_tables.keys())}\n"
    )
    env.Exit(1)

# --- 2. Flash Mode & Arduino Memory Type Check ---
flash_mode = env.GetProjectOption(
    "board_build.flash_mode",
    board_config.get("build.flash_mode", ""),
).lower()

if flash_mode == "qio":
    memory_type = env.GetProjectOption(
        "board_build.arduino.memory_type",
        board_config.get("build.arduino.memory_type", ""),
    )
    if not memory_type:
        board_config.update("build.arduino.memory_type", "qio_qspi")
else:
    sys.stderr.write(
        f"Error: Unsupported flash mode '{flash_mode}'. "
        f"Expected 'qio'.\n"
    )
    env.Exit(1)

# --- 3. Board Pin & Feature Definitions ---
board_id = env.subst("$BOARD")

board_defines = {
    "kabani-4mb-esp32-s3-devkitc-1": [
        ("SD_CS_PIN", 12),
        ("SD_MISO_PIN", 39),
        ("SD_MOSI_PIN", 14),
        ("SD_CLK_PIN", 40),
        ("SDMMC_CLK_PIN", 40),
        ("SDMMC_CMD_PIN", 14),
        ("SDMMC_D0_PIN", 39),
        ("SDMMC_D1_PIN", 12),
        ("SDMMC_D2_PIN", 13),
        ("SDMMC_D3_PIN", 15),
        ("SDMMC_FREQ", 40000000),
        ("PRINTDROP_LED_PIN", 48),
        ("PRINTDROP_LED_ACTIVE_HIGH", 1),
        ("PRINTDROP_BUTTON_PIN", 0),
        ("PRINTDROP_BUTTON_ACTIVE_LOW", 1),
        "USE_SDIO",
        ("SDMMC_WIDTH", 4),
    ],
    "lilygo-t-dongle-s3": [
        ("SD_CS_PIN", 18),
        ("SD_MISO_PIN", 14),
        ("SD_MOSI_PIN", 16),
        ("SD_CLK_PIN", 12),
        ("SDMMC_CLK_PIN", 12),
        ("SDMMC_CMD_PIN", 16),
        ("SDMMC_D0_PIN", 14),
        ("SDMMC_D1_PIN", 17),
        ("SDMMC_D2_PIN", 21),
        ("SDMMC_D3_PIN", 18),
        ("SDMMC_FREQ", 40000000),
        ("PRINTDROP_LED_PIN", 40),
        ("PRINTDROP_LED_ACTIVE_HIGH", 1),
        ("PRINTDROP_BUTTON_PIN", 0),
        ("PRINTDROP_BUTTON_ACTIVE_LOW", 1),
        "USE_SDIO",
        ("SDMMC_WIDTH", 4),

        "LED_STYLE_RGB",
        ("LED_CHIP", "APA102"),
        ("LED_DI_PIN", 40),
        ("LED_CI_PIN", 39),
        ("LED_BRIGHTNESS", 50),

        "LCD_DISPLAY",
        # Prevent TFT_eSPI from loading the default User_Setup.h
        ("USER_SETUP_LOADED", 1),
        # *MUST* set USE_HSPI_PORT with any recent espressif32 platform release or will hang at tft.init()
        ("USE_HSPI_PORT", 1),
        # In many cases, descriptions like "up", "down", "normal", "inverted" are dependent on how the hardware 
        # is installed and might differ, so allow redefining those terms in the UI, provide defaults here only 
        # for the supported/desired options: LCD_ORIENT0 ... LCD_ORIENT3.  If none are defined, the UI will 
        # present all 4 of them as numeric options, if ANY are defined, the UI will *only* expose those.
        # These get stored in the NVS preferences, so are completely redefinable at runtime, this is only what
        # will get set on factory reset/default.
        ("LCD_ORIENT1",'\\"QWIIC connector down\\"'),
        ("LCD_ORIENT3",'\\"QWIIC connector up\\"'),
        # Default orientation (0..3) sent to tft.setRotation()
        ("LCD_DEFAULT_ORIENT", 3),

        # Display driver and color/panel offsets (matches Setup209_LilyGo_T_Dongle_S3.h)
        ("ST7735_DRIVER", 1),
        ("TFT_WIDTH", 80),
        ("TFT_HEIGHT", 160),
        ("ST7735_GREENTAB160x80", 1),
        ("TFT_RGB_ORDER", "TFT_BGR"),
        ("TFT_INVERSION_ON", 1),

        # ESP32-S3 SPI pinout for T-Dongle-S3, no touch screen, so TOUCH_CS=-1 to disable that code
        ("TFT_MOSI", 3),
        ("TFT_SCLK", 5),
        ("TFT_CS", 4),
        ("TFT_DC", 2),
        ("TFT_RST", 1),
        ("TFT_BL", 38),
        ("TFT_BACKLIGHT_ON", "LOW"),
				("TOUCH_CS", -1),


        # Fonts
        ("LOAD_GLCD", 1),
        ("LOAD_FONT2", 1),
        ("LOAD_FONT4", 1),
        ("LOAD_FONT6", 1),
        ("LOAD_FONT7", 1),
        ("LOAD_FONT8", 1),
        ("LOAD_GFXFF", 1),
        ("SMOOTH_FONT", 1),

        # SPI frequency (27 MHz)
        ("SPI_FREQUENCY", 27000000),
    ],
}

if board_id in board_defines:
    # make #defines for the board ID in string form, and a bootlogo include file for LCD boards
    # note there's no harm in defining LCD_BOOTLOGO_H even for non-LCD boards since its inclusion and all the rest of lcd.cpp is #ifdef'd out by LCD_DISPLAY anyway
    env.Append(CPPDEFINES=board_defines[board_id] + [
        ("PIO_BOARD_ID", f'\\"{board_id}\\"'),
        ("LCD_BOOTLOGO_H", f'\\"bootlogo-{board_id}.h\\"'),
    ])

    # skip compilation of FastLED and/or TFT_eSPI if unused - will get compile errors from TFT_eSPI for non-LCD boards due to missing pin defs
    ignored_libs = []
    if "LED_STYLE_RGB" not in board_defines[board_id]:
        ignored_libs.append("FastLED")
    if "LCD_DISPLAY" not in board_defines[board_id]:
        ignored_libs.append("TFT_eSPI")

    if ignored_libs:
        env.GetProjectConfig().set(f"env:{env.subst('$PIOENV')}", "lib_ignore", ignored_libs)

else:
    sys.stderr.write(
        f"Error: No pin definitions configured for board '{board_id}'. "
        f"Supported boards: {', '.join(board_defines.keys())}\n"
    )
    env.Exit(1)

# --- 4. Delete main.cpp.o to force a rebuild if any file in src/ or include/ is newer so build time gets updated even if main wasn't going to be recompiled ---
main_obj = os.path.join(env.subst("$BUILD_DIR"), "src", "printdrop", "main.cpp.o")

if os.path.isfile(main_obj):
    obj_mtime = os.path.getmtime(main_obj)
    for watch_dir in (env.subst("$PROJECT_SRC_DIR"), env.subst("$PROJECT_INCLUDE_DIR")):
        if not os.path.isdir(watch_dir):
            continue
        if any(
            os.path.getmtime(os.path.join(root, f)) > obj_mtime
            for root, _, files in os.walk(watch_dir)
            for f in files
        ):
            os.remove(main_obj)
            break

# Also delete firmware.bin to force its relink (and LittleFS + unified binary rebuild) if data/ folder changed
if env.subst("$PIOENV").startswith("printdrop"):
    data_dir = env.subst("$PROJECT_DATA_DIR")
    app_bin_path = os.path.join(env.subst("$BUILD_DIR"), "firmware.bin")
    if os.path.isdir(data_dir) and os.path.isfile(app_bin_path):
        bin_mtime = os.path.getmtime(app_bin_path)
        if any(
            os.path.getmtime(root) > bin_mtime
            or any(os.path.getmtime(os.path.join(root, f)) > bin_mtime for f in files)
            for root, _, files in os.walk(data_dir)
        ):
            os.remove(app_bin_path)

import csv

# --- 5. Explicit LittleFS & Unified Binary Build ---

# Generate the desired version from the PRINTDROP_VER_BASE #define from config.h and the USE_SDIO parameter
# this is complicated by env:printdrop_spi forcibly undefining USE_SDIO to handle SPI mode on SDIO-capable boards
# 
import re

def get_printdrop_version(env):
    """Extracts PRINTDROP_VER_BASE from config.h and appends '-spi' if USE_SDIO is not active."""
    version = "0.0.0"
    for base_dir in (env.subst("$PROJECT_INCLUDE_DIR"), env.subst("$PROJECT_SRC_DIR")):
        for root, _, files in os.walk(base_dir):
            if "config.h" in files:
                config_path = os.path.join(root, "config.h")
                with open(config_path, mode="r", encoding="utf-8") as f:
                    match = re.search(
                        r'^\s*#define\s+PRINTDROP_VER_BASE\s+"([^"]+)"',
                        f.read(),
                        re.MULTILINE,
                    )
                    if match:
                        version = match.group(1)
                        break
        if version != "0.0.0":
            break

    has_sdio = any(
        item == "USE_SDIO" or (isinstance(item, (list, tuple)) and item[0] == "USE_SDIO")
        for item in env.get("CPPDEFINES", [])
    )

    build_flags = [str(f) for f in env.Flatten(env.get("BUILD_FLAGS", []))]
    undef_sdio = any(
        flag == "-UUSE_SDIO"
        or (i > 0 and build_flags[i - 1] == "-U" and flag == "USE_SDIO")
        for i, flag in enumerate(build_flags)
    )

    if not has_sdio or undef_sdio:
        version += "-spi"

    return version

def get_littlefs_partition(csv_file_path):
    """Returns (offset, size) strings for the LittleFS/SPIFFS partition from the CSV."""
    if not os.path.isfile(csv_file_path):
        return None, None
    with open(csv_file_path, mode="r", encoding="utf-8") as f:
        for row in csv.reader(f):
            if not row or row[0].strip().startswith("#"):
                continue
            parts = [col.strip() for col in row]
            if len(parts) >= 5:
                name, p_type, sub_type, offset, size = parts[:5]
                if name in ("spiffs", "littlefs") or sub_type in ("spiffs", "littlefs"):
                    return offset, size
    return None, None

def build_littlefs_and_merge(source, target, env):
    build_dir = env.subst("$BUILD_DIR")
    app_bin = str(target[0])  # $BUILD_DIR/firmware.bin
    version = get_printdrop_version(env)
    merged_bin = os.path.join(build_dir, f"printdrop_{version}_{board_id}_unified.bin")

    # 1. Bootloader (0x0), partition table (0x8000), and boot_app0 (0xe000)
    flash_images = list(env.Flatten(env.get("FLASH_EXTRA_IMAGES", [])))

    # 2. Main application binary (0x10000)
    app_offset = env.subst("$ESP32_APP_OFFSET")
    flash_images.extend([app_offset, app_bin])

    # 3. Build littlefs.bin explicitly using mklittlefs and partition CSV dimensions
    partition_csv = board_config.get("build.partitions", "")
    fs_offset, fs_size = get_littlefs_partition(partition_csv)
    data_dir = env.subst("$PROJECT_DATA_DIR")
    littlefs_bin = os.path.join(build_dir, "littlefs.bin")

    if fs_offset and fs_size and os.path.isdir(data_dir):
        mklittlefs_dir = env.PioPlatform().get_package_dir("tool-mklittlefs")
        if not mklittlefs_dir:
            env.PioPlatform().install_package("tool-mklittlefs")
            mklittlefs_dir = env.PioPlatform().get_package_dir("tool-mklittlefs")
        mklittlefs_exe = os.path.join(
            mklittlefs_dir,
            "mklittlefs.exe" if os.name == "nt" else "mklittlefs",
        )
        # Standard ESP32 LittleFS parameters: block=4096, page=256
        mkfs_cmd = [
            mklittlefs_exe,
            "-c", data_dir,
            "-b", "4096",
            "-p", "256",
            "-s", str(int(fs_size, 0)),
            littlefs_bin,
        ]
        sys.stdout.write(f"Building LittleFS image ({fs_size} bytes) -> {littlefs_bin}\n")
        if env.Execute(" ".join(f'"{c}"' if " " in str(c) else str(c) for c in mkfs_cmd)) != 0:
            sys.stderr.write("Error: Failed to build littlefs.bin\n")
            env.Exit(1)

        flash_images.extend([fs_offset, littlefs_bin])
        sys.stdout.write(f"Including LittleFS at offset {fs_offset}\n")
    else:
        sys.stdout.write(
            "Note: Skipping LittleFS (missing data/ directory or FS partition in CSV).\n"
        )

    # 4. Merge all segments into the unified binary using esptool v5
    mcu = board_config.get("build.mcu", "esp32s3")
    objcopy_path = env.subst("$OBJCOPY")
    if os.name == "nt" and not objcopy_path.lower().endswith(".exe") and os.path.isfile(objcopy_path + ".exe"):
        objcopy_path += ".exe"
    elif not os.path.isfile(objcopy_path) and os.path.isfile(objcopy_path + ".py"):
        objcopy_path += ".py"

    if objcopy_path.lower().endswith(".py"):
        esptool_prefix = [env.subst("$PYTHONEXE"), objcopy_path]
    else:
        esptool_prefix = [objcopy_path]
   
    merge_cmd = esptool_prefix + [
        "--chip", mcu,
        "merge-bin",
        "-o", merged_bin,
    ] + flash_images

    sys.stdout.write(f"Generating unified binary: {merged_bin}\n")
    if env.Execute(" ".join(f'"{c}"' if " " in str(c) else str(c) for c in merge_cmd)) != 0:
        sys.stderr.write("Error: Failed to merge unified binary\n")
        env.Exit(1)

# Register post-action directly on firmware.bin for PrintDrop builds
if env.subst("$PIOENV").startswith("printdrop"):
    env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", build_littlefs_and_merge)
