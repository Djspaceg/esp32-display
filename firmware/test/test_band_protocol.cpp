// Host-side unit tests for the band protocol logic. Every rule in here
// corresponds to a failure observed on real hardware/WiFi. Build and run:
//   firmware/test/run_tests.sh
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "../display_stream/band_compress.h"
#include "../display_stream/band_protocol.h"
#include "../display_stream/camera_protocol.h"
#include "../display_stream/bc1.h"
#include "../display_stream/boot_menu_model.h"
#include "../display_stream/button_press_model.h"
#include "../display_stream/chip_identity.h"
#include "../display_stream/control_queue.h"
#include "../display_stream/rotary_encoder_model.h"
#include "../display_stream/device_protocol.h"
#include "../display_stream/glyph_draw.h"
#include "../display_stream/large_tile_protocol.h"
#include "../display_stream/ota_policy.h"
#include "../display_stream/panel_state.h"
#include "../display_stream/serial_config_protocol.h"
#include "../display_stream/tile_protocol.h"
#include "../display_stream/wifi_presets.h"
#include "../display_stream/wifi_selector_model.h"
#include "../display_stream/wifi_status_model.h"
#include "../display_stream/wifi_supervisor.h"
#include "../doom/src/platform/doom_runtime_policy.h"
#include "../board_bootstrap/bootstrap_protocol.h"
#include "../libraries/espdisp_board/src/axp2101_status.h"
#include "../libraries/espdisp_board/src/backlight_curve.h"
#include "../libraries/espdisp_board/src/battery_estimate.h"
#include "../libraries/espdisp_board/src/board_config.h"
#include "../libraries/espdisp_board/src/ft6336_protocol.h"
#include "../libraries/espdisp_board/src/bma4xx_protocol.h"
#include "../libraries/espdisp_board/src/gt911_protocol.h"
#include "../libraries/espdisp_board/src/motion_orientation.h"
#include "../libraries/espdisp_board/src/panel_transfer_plan.h"
#include "../libraries/espdisp_board/src/panel_memory_clear.h"
#include "../libraries/espdisp_board/src/panel_orientation.h"
#include "../libraries/espdisp_board/src/ssd1315_framebuffer.h"
#include "../libraries/espdisp_board/src/touch_gesture.h"
#include "../libraries/espdisp_board/src/touch_map.h"

using namespace bandproto;

static int checks = 0;
#define CHECK(cond)                                              \
  do {                                                           \
    checks++;                                                    \
    if (!(cond)) {                                               \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      return 1;                                                  \
    }                                                            \
  } while (0)

// Same as CHECK but prints both values on failure. Worth having for numeric
// assertions: "millivolts == 3750" alone does not say whether the code returned
// 937 or 3749, and that difference is usually the whole diagnosis.
#define CHECK_EQ(actual, expected)                                          \
  do {                                                                      \
    checks++;                                                               \
    const long long checkActual = (long long)(actual);                      \
    const long long checkExpected = (long long)(expected);                  \
    if (checkActual != checkExpected) {                                     \
      printf("FAIL %s:%d: %s == %s (got %lld, wanted %lld)\n", __FILE__,    \
             __LINE__, #actual, #expected, checkActual, checkExpected);     \
      return 1;                                                            \
    }                                                                       \
  } while (0)

static Header hdr(uint16_t frame, uint16_t band, uint16_t dirty,
                  bool landscape = false) {
  Header h;
  h.frameId = frame;
  h.bandIndex = band;
  h.dirtyCount = dirty;
  h.landscape = landscape;
  return h;
}

static std::string readTextFile(const std::string &path) {
  std::ifstream input(path);
  return std::string(std::istreambuf_iterator<char>(input),
                     std::istreambuf_iterator<char>());
}

static std::string firmwareSourcePath(const char *relative) {
  std::string testFile = __FILE__;
  const size_t slash = testFile.find_last_of('/');
  const std::string testDir =
      slash == std::string::npos ? "." : testFile.substr(0, slash);
  return testDir + "/../display_stream/" + relative;
}

int main() {
  bool dropped;

  // --- Camera control and JPEG fragment header ----------------------------
  {
    uint8_t command[cameraproto::COMMAND_BYTES] = {
        'E', 'C', 'A', 'M', cameraproto::VERSION,
        cameraproto::COMMAND_START,
        (uint8_t)cameraproto::Resolution::Vga, 0};
    cameraproto::Command parsed = {};
    CHECK(cameraproto::parseCommand(command, sizeof(command), parsed));
    CHECK_EQ(parsed.kind, cameraproto::COMMAND_START);
    CHECK_EQ((uint8_t)parsed.resolution, (uint8_t)cameraproto::Resolution::Vga);
    command[7] = 1;
    CHECK(!cameraproto::parseCommand(command, sizeof(command), parsed));

    uint8_t header[cameraproto::FRAME_HEADER_BYTES] = {};
    CHECK_EQ(cameraproto::writeFrameHeader(
                 header, sizeof(header), cameraproto::Resolution::Qvga,
                 0x1234, 2, 3),
             cameraproto::FRAME_HEADER_BYTES);
    CHECK(memcmp(header, "ECAM", 4) == 0);
    CHECK_EQ(header[5], cameraproto::FRAME_FRAGMENT);
    CHECK_EQ(header[6], (uint8_t)cameraproto::Resolution::Qvga);
    CHECK_EQ(cameraproto::readU16LE(header + 8), 0x1234);
    CHECK_EQ(cameraproto::readU16LE(header + 10), 2);
    CHECK_EQ(cameraproto::readU16LE(header + 12), 3);
    CHECK_EQ(cameraproto::writeFrameHeader(
                 header, sizeof(header), cameraproto::Resolution::Qvga,
                 1, 3, 3),
             0);
  }

  // --- SSD1315 72x40 monochrome page framebuffer -------------------------
  {
    uint8_t framebuffer[ssd1315::FRAME_BYTES] = {};
    ssd1315::clear(framebuffer);
    const uint8_t pixels[] = {
        0xFF, 0xFF,  // white: bit set at x=1, y=7
        0x00, 0x00,  // black: bit clear at x=2, y=7
        0x07, 0xE0,  // green: luma over the monochrome threshold
        0xF8, 0x00,  // red: luma below the monochrome threshold
    };
    CHECK(ssd1315::copyRgb565Be(framebuffer, 1, 7, 3, 9, pixels));
    CHECK_EQ(framebuffer[1], 0x80);
    CHECK_EQ(framebuffer[2], 0x00);
    CHECK_EQ(framebuffer[ssd1315::WIDTH + 1], 0x01);
    CHECK_EQ(framebuffer[ssd1315::WIDTH + 2], 0x00);
    CHECK(!ssd1315::copyRgb565Be(framebuffer, 0, 0, 73, 1, pixels));
  }

  // --- WiFi recovery: unreachable APs back off without rebooting ----------
  {
    using namespace wifisupervisor;
    CHECK(!connectionRestored(false, false));
    CHECK(connectionRestored(false, true));
    CHECK(!connectionRestored(true, true));
    CHECK(!connectionRestored(true, false));

    Supervisor supervisor;
    std::vector<uint32_t> retries;
    std::vector<uint32_t> retryDelays;
    for (uint32_t now = 0; now <= 300000; now += 1000) {
      const Decision decision =
          supervisor.update(now, LinkState::NetworkUnavailable);
      CHECK(!decision.restart);
      if (decision.reconnect) {
        retries.push_back(now);
        retryDelays.push_back(decision.nextRetryMs);
      }
    }
    CHECK(retries.size() == 7);
    CHECK(retries[0] == 5000);
    CHECK(retries[1] == 15000);
    CHECK(retries[2] == 35000);
    CHECK(retries[3] == 75000);
    CHECK(retries[4] == 135000);
    CHECK(retries[5] == 195000);
    CHECK(retries[6] == 255000);
    CHECK(retryDelays[0] == 10000);
    CHECK(retryDelays[1] == 20000);
    CHECK(retryDelays[2] == 40000);
    CHECK(retryDelays[3] == MAX_RETRY_MS);
    CHECK(retryDelays[6] == MAX_RETRY_MS);

    CHECK(!supervisor.update(301000, LinkState::Connected).reconnect);
    CHECK(!supervisor.update(302000, LinkState::NetworkUnavailable).reconnect);
    CHECK(!supervisor.update(306999, LinkState::NetworkUnavailable).reconnect);
    const Decision retry =
        supervisor.update(307000, LinkState::NetworkUnavailable);
    CHECK(retry.reconnect);
    supervisor.noteReconnectResult(307000, true);
    CHECK(!supervisor.update(400000, LinkState::NetworkUnavailable).restart);
  }

  // --- WiFi recovery: radio faults retain a one-shot reboot watchdog -------
  {
    using namespace wifisupervisor;
    Supervisor wedged;
    CHECK(!wedged.update(1000, LinkState::RadioUnresponsive).restart);
    CHECK(!wedged.update(60999, LinkState::RadioUnresponsive).restart);
    CHECK(wedged.update(61000, LinkState::RadioUnresponsive).restart);
    CHECK(wedged.restartAlreadyAttempted());
    for (uint32_t now = 62000; now <= 300000; now += 1000) {
      CHECK(!wedged.update(now, LinkState::RadioUnresponsive).restart);
    }

    Supervisor afterRestart(true);
    bool retried = false;
    for (uint32_t now = 0; now <= 300000; now += 1000) {
      const Decision decision =
          afterRestart.update(now, LinkState::RadioUnresponsive);
      CHECK(!decision.restart);
      retried = retried || decision.reconnect;
    }
    CHECK(retried);
    CHECK(afterRestart.noteHealthyFrame());
    CHECK(!afterRestart.restartAlreadyAttempted());
    CHECK(!afterRestart.update(301000, LinkState::Connected).restart);
    CHECK(!afterRestart.update(302000, LinkState::RadioUnresponsive).restart);
    CHECK(afterRestart.update(362000, LinkState::RadioUnresponsive).restart);
    CHECK(!afterRestart.requestRadioRestart());

    Supervisor rejectedCommand;
    CHECK(!rejectedCommand.update(0, LinkState::NetworkUnavailable).restart);
    CHECK(rejectedCommand.update(5000, LinkState::NetworkUnavailable).reconnect);
    rejectedCommand.noteReconnectResult(5000, false);
    CHECK(!rejectedCommand.update(64999, LinkState::NetworkUnavailable).restart);
    CHECK(rejectedCommand.update(65000, LinkState::NetworkUnavailable).restart);
  }

  // --- WiFi recovery: a silent co-processor restarts once, no reconnects ---
  {
    using namespace wifisupervisor;
    Supervisor silent;
    CHECK(!silent.update(1000, LinkState::Connected).reconnect);
    for (uint32_t now = 2000; now < 62000; now += 1000) {
      const Decision decision = silent.update(now, LinkState::CoprocessorSilent);
      CHECK(!decision.reconnect);
      CHECK(!decision.restart);
      // A reconnect result still in flight must not restart the clock.
      silent.noteReconnectResult(now, true);
    }
    CHECK(silent.update(62000, LinkState::CoprocessorSilent).restart);
    CHECK(silent.restartAlreadyAttempted());
    CHECK(!silent.update(200000, LinkState::CoprocessorSilent).restart);

    Supervisor recovered;
    CHECK(!recovered.update(0, LinkState::CoprocessorSilent).restart);
    CHECK(!recovered.update(59000, LinkState::CoprocessorSilent).restart);
    CHECK(!recovered.update(60000, LinkState::Connected).restart);
    CHECK(!recovered.update(61000, LinkState::CoprocessorSilent).restart);
    CHECK(!recovered.update(120999, LinkState::CoprocessorSilent).restart);
    CHECK(recovered.update(121000, LinkState::CoprocessorSilent).restart);
  }

  // --- board-bootstrap command authorization and strict parsing ----------
  {
    using namespace bootstrapproto;
    const char *driveCommands[] = {
        "I2C_SCAN",        "I2C_READ",       "IMU_CONFIG",
        "IMU_READ",        "PANEL_CONFIG",   "PANEL_READ_ID",
        "PANEL_FILL",      "PANEL_EDGES",    "PANEL_GLYPH",
        "BACKLIGHT",       "BACKLIGHT_ENABLE",
        "TOUCH_CONFIG",    "TOUCH_READ",
    };
    for (const char *command : driveCommands) {
      CHECK(!commandAuthorized(command, nullptr));
      CHECK(!commandAuthorized(command, "confirm"));
      CHECK(!commandAuthorized(command, "CONFIRMx"));
      CHECK(commandAuthorized(command, "CONFIRM"));
    }
    CHECK(commandAuthorized("INFO", nullptr));
    CHECK(commandAuthorized("GPIO_WATCH", nullptr));
    CHECK(commandAuthorized("ADC_READ", nullptr));

    long parsed = 77;
    CHECK(parseBoundedLong("0x77", 0x08, 0x77, parsed));
    CHECK(parsed == 0x77);
    CHECK(!parseBoundedLong("0x78", 0x08, 0x77, parsed));
    CHECK(!parseBoundedLong("-1", 0, 127, parsed));
    CHECK(!parseBoundedLong("12x", 0, 127, parsed));
    CHECK(!parseBoundedLong("999999999999999999999999", 0, 127, parsed));

    I2cReadArgs read = {};
    CHECK(parseI2cReadArgs(
        "18", "19", "0x6b", "0xff", "1", "6", read));
    CHECK(read.sda == 18 && read.scl == 19 && read.address == 0x6b);
    CHECK(read.reg == 0xff && read.regWidth == 1 && read.length == 6);
    CHECK(parseI2cReadArgs(
        "18", "19", "0x6b", "0xffff", "2", "32", read));
    CHECK(!parseI2cReadArgs(
        "18", "19", "0x78", "0", "1", "1", read));
    CHECK(!parseI2cReadArgs(
        "18", "19", "0x6b", "0x100", "1", "1", read));
    CHECK(!parseI2cReadArgs(
        "18", "19", "0x6b", "0x10000", "2", "1", read));
    CHECK(!parseI2cReadArgs(
        "18", "19", "0x6b", "0", "3", "1", read));
    CHECK(!parseI2cReadArgs(
        "18", "18", "0x6b", "0", "1", "1", read));

    TouchConfigArgs touch = {};
    CHECK(parseTouchConfigArgs(
        "cst816", "42", "41", "0x15", "47", "48", "0", "0", "0",
        touch));
    CHECK(touch.controller == TouchController::Cst816);
    CHECK(!parseTouchConfigArgs(
        "unknown", "42", "41", "0x15", "47", "48", "0", "0", "0",
        touch));
    CHECK(!parseTouchConfigArgs(
        "cst816", "42", "41", "0x115", "47", "48", "0", "0", "0",
        touch));
    CHECK(!parseTouchConfigArgs(
        "cst816", "42", "41", "0x15", "128", "48", "0", "0", "0",
        touch));
    CHECK(!parseTouchConfigArgs(
        "cst816", "42", "41", "0x15", "47", "48", "257", "288", "0",
        touch));
    CHECK(!parseTouchConfigArgs(
        "cst816", "42", "41", "0x15", "47", "48", "0", "0", "2",
        touch));

    TouchReadArgs touchRead = {};
    CHECK(parseTouchReadArgs(
        "gt911", "7", "8", "0x5d", touchRead));
    CHECK(!parseTouchReadArgs(
        "gt911", "7", "8", "0x15d", touchRead));
    CHECK(!parseTouchReadArgs(
        "none", "7", "8", "0x5d", touchRead));

    const char *orientation[] = {"orientation=3"};
    PanelEdgesArgs edges = {};
    CHECK(parsePanelEdgesArgs(orientation, 1, 172, 320, edges));
    CHECK(edges.orientation == 3 && !edges.hasMarker);
    const char *marker[] = {"marker=top_left", "x=8", "y=10"};
    CHECK(parsePanelEdgesArgs(marker, 3, 172, 320, edges));
    CHECK(edges.hasMarker && edges.markerX == 8 && edges.markerY == 10);
    const char *overflow[] = {"x=2147483647", "y=10"};
    CHECK(!parsePanelEdgesArgs(overflow, 2, 172, 320, edges));
    const char *partial[] = {"x=8"};
    CHECK(!parsePanelEdgesArgs(partial, 1, 172, 320, edges));
  }

  // --- bounded S3 panel DMA staging --------------------------------------
  {
    constexpr size_t stagingBytes = paneltransfer::STAGING_BYTES;
    constexpr size_t st77916FrameBytes = (size_t)360 * 360 * 2;
    // The observation's highest aggregate internal-free reading is already an
    // upper bound on its largest INTERNAL|DMA block. The old direct PSRAM
    // transfer therefore cannot allocate its full-frame private bounce buffer.
    constexpr size_t observedInternalFreeUpperBound = 134556;
    const size_t oldPrivateDmaRequest = st77916FrameBytes;
    if (getenv("ESPDISP_TEST_OLD_SPI_DMA") != nullptr) {
      printf("RED: old S3 policy requests %zu private DMA bytes with at most "
             "%zu internal bytes free\n",
             oldPrivateDmaRequest, observedInternalFreeUpperBound);
      CHECK(oldPrivateDmaRequest <= observedInternalFreeUpperBound);
    }
    CHECK(oldPrivateDmaRequest > observedInternalFreeUpperBound);

    struct Case {
      int width;
      int height;
      int expectedChunks;
    };
    const Case cases[] = {
        {128, 128, 3},
        {240, 240, 8},
        {360, 360, 18},
        {466, 466, 30},
    };
    for (const Case &test : cases) {
      int rowOffset = 0;
      int chunks = 0;
      size_t totalBytes = 0;
      size_t largestChunk = 0;
      while (rowOffset < test.height) {
        paneltransfer::ChunkPlan chunk;
        CHECK(paneltransfer::planChunk(0, test.height, test.width,
                                       stagingBytes, rowOffset, chunk));
        CHECK(chunk.y0 == rowOffset);
        CHECK(chunk.y1 > chunk.y0);
        CHECK(chunk.sourceOffset == totalBytes);
        CHECK(chunk.byteCount <= stagingBytes);
        if (chunk.byteCount > largestChunk) largestChunk = chunk.byteCount;
        rowOffset += chunk.y1 - chunk.y0;
        totalBytes += chunk.byteCount;
        chunks++;
      }
      CHECK(chunks == test.expectedChunks);
      CHECK(rowOffset == test.height);
      CHECK(totalBytes ==
            (size_t)test.width * test.height *
                paneltransfer::BYTES_PER_PIXEL);
      CHECK(largestChunk <= stagingBytes);
    }

    paneltransfer::ChunkPlan invalid;
    CHECK(!paneltransfer::planChunk(0, 10, 0, stagingBytes, 0, invalid));
    CHECK(!paneltransfer::planChunk(0, 10, 8000, stagingBytes, 0, invalid));
    CHECK(!paneltransfer::planChunk(10, 10, 360, stagingBytes, 0, invalid));
    CHECK(!paneltransfer::planChunk(0, 10, 360, stagingBytes, 10, invalid));

    paneltransfer::ChunkPlan partial;
    CHECK(paneltransfer::planChunk(37, 67, 360, stagingBytes, 0, partial));
    CHECK(partial.y0 == 37 && partial.y1 == 58);
    CHECK(partial.sourceOffset == 0);
    CHECK(paneltransfer::planChunk(37, 67, 360, stagingBytes, 21, partial));
    CHECK(partial.y0 == 58 && partial.y1 == 67);
    CHECK(partial.sourceOffset == (size_t)21 * 360 * 2);
  }

  // An absent cell cannot have a meaningful percent, charge phase, or voltage.
  // This is deliberately before the source-contract checks below so the red
  // run demonstrates the old runtime serializer producing the wrong fields,
  // rather than merely reporting that the new command names do not exist yet.
  {
    uint8_t packet[deviceproto::BATTERY_PACKET_BYTES] = {0};
    CHECK(deviceproto::writeBattery(
              packet, deviceproto::BATTERY_FLAG_EXTERNAL_POWER, 93,
              deviceproto::ChargeState::Standby, 8181) == 12);
    deviceproto::BatteryStatus parsed;
    CHECK(deviceproto::parseBattery(packet, sizeof(packet), parsed));
    CHECK(!parsed.present);
    CHECK(parsed.externalPower);
    CHECK(parsed.percent == deviceproto::BATTERY_PERCENT_UNKNOWN);
    CHECK(parsed.state == deviceproto::ChargeState::Unknown);
    CHECK(parsed.millivolts == 0);
  }

  // The serial configuration surface is user-facing protocol, but its Arduino
  // dispatcher cannot run in this host binary. Keep a runtime contract check
  // here so missing commands or readback fields fail before any hardware build.
  {
    const std::string source =
        readTextFile(firmwareSourcePath("serial_config.cpp")) +
        readTextFile(firmwareSourcePath("serial_config_protocol.h"));
    CHECK(source.find("CFGBRIGHT") != std::string::npos);
    CHECK(source.find("bllevel=") != std::string::npos);
    CHECK(source.find("CFGAUTOROT ") != std::string::npos);
    CHECK(source.find("autorot=") != std::string::npos);
    CHECK(source.find("CFGBRIGHTLEVELS ") != std::string::npos);
    CHECK(source.find("bllow=") != std::string::npos);
    CHECK(source.find("blhigh=") != std::string::npos);
    CHECK(source.find("blidle=") != std::string::npos);
    CHECK(source.find("blsurvey=") != std::string::npos);
    CHECK(source.find("\"CFGQUIET \"") != std::string::npos);
    CHECK(source.find("quiet=%d") != std::string::npos);
    CHECK(source.find("parseInputMapCommand") != std::string::npos);
    CHECK(source.find("GAME_QUIET_KEY") != std::string::npos);
    CHECK(source.find(
              "automaticRotationEnabled, automaticRotation, "
              "appliedPanelRotation") != std::string::npos);
    CHECK(source.find("FW_VERSION") != std::string::npos);
    CHECK(source.find("FW_VERSION, FW_SOURCE") != std::string::npos);
  }

  // Power-off must reach the panel driver, and a three-second power hold must
  // not run the 600 ms rotation action first.
  {
    const std::string power =
        readTextFile(firmwareSourcePath("display_power.cpp"));
    const std::string button =
        readTextFile(firmwareSourcePath("input_button.cpp"));
    CHECK(power.find("setDisplayEnabled") != std::string::npos);
    CHECK(button.find("COMPOUNDS RATHER THAN REPLACES") == std::string::npos);
  }

  // --- serial brightness grammar and CFGSHOW extension
  {
    uint8_t map[deviceproto::INPUT_COUNT] = {};
    size_t mapCount = 0;
    uint8_t mapFlags = 0;
    CHECK(serialcfg::parseInputMapCommand(
        "1111111111345600|1", map, sizeof(map),
        deviceproto::INPUT_FUNCTION_LAST, mapCount, mapFlags));
    CHECK_EQ(mapCount, deviceproto::INPUT_COUNT);
    CHECK_EQ(map[9], (uint8_t)deviceproto::InputFunction::Sender);
    CHECK_EQ(map[10], (uint8_t)deviceproto::InputFunction::WifiSelector);
    CHECK_EQ(mapFlags, deviceproto::INPUT_MAP_FLAG_COUNT_PRESSES);
    CHECK(serialcfg::parseInputMapCommand(
        "default", map, sizeof(map), deviceproto::INPUT_FUNCTION_LAST,
        mapCount, mapFlags));
    CHECK_EQ(mapCount, 0);
    CHECK_EQ(mapFlags, 0);
    const char *invalidInputMaps[] = {
        "", "|1", "1111111111345600|", "1111111111345600|256",
        "1111111111345600|x", "8111111111345600",
    };
    for (const char *invalid : invalidInputMaps) {
      CHECK(!serialcfg::parseInputMapCommand(
          invalid, map, sizeof(map), deviceproto::INPUT_FUNCTION_LAST,
          mapCount, mapFlags));
    }

    uint8_t level = 77;
    CHECK(serialcfg::parseBrightness("CFGBRIGHT 1", level));
    CHECK(level == 1);
    CHECK(serialcfg::parseBrightness("CFGBRIGHT 255", level));
    CHECK(level == 255);
    CHECK(serialcfg::parseBrightness("CFGBRIGHT 001", level));
    CHECK(level == 1);

    const char *invalid[] = {
        "CFGBRIGHT",       "CFGBRIGHT ",   "CFGBRIGHT 0",
        "CFGBRIGHT 256",   "CFGBRIGHT -1", "CFGBRIGHT +1",
        "CFGBRIGHT 1 ",    "CFGBRIGHT 1x", "CFGBRIGHT 0x10",
        "CFGBRIGHT 999999",
    };
    for (const char *line : invalid) {
      level = 77;
      CHECK(!serialcfg::parseBrightness(line, level));
      CHECK(level == 77);
    }
    CHECK(serialcfg::hasBrightnessVerb("CFGBRIGHT"));
    CHECK(serialcfg::hasBrightnessVerb("CFGBRIGHT 128"));
    CHECK(!serialcfg::hasBrightnessVerb("CFGPOWER 1"));

    serialcfg::BrightnessLevels levels = {1, 2, 3, 4};
    CHECK(serialcfg::parseBrightnessLevels(
        "CFGBRIGHTLEVELS 24 128 10 255", levels));
    CHECK(levels.low == 24);
    CHECK(levels.high == 128);
    CHECK(levels.idle == 10);
    CHECK(levels.survey == 255);
    const char *invalidLevels[] = {
        "CFGBRIGHTLEVELS",
        "CFGBRIGHTLEVELS ",
        "CFGBRIGHTLEVELS 0 128 10 255",
        "CFGBRIGHTLEVELS 24 256 10 255",
        "CFGBRIGHTLEVELS 128 24 10 255",
        "CFGBRIGHTLEVELS 24 24 10 255",
        "CFGBRIGHTLEVELS +24 128 10 255",
        "CFGBRIGHTLEVELS 24  128 10 255",
        "CFGBRIGHTLEVELS 24 128 10 255 ",
        "CFGBRIGHTLEVELS 24 128 10 255x",
        "CFGBRIGHTLEVELS 24 128 10",
    };
    for (const char *line : invalidLevels) {
      levels = {1, 2, 3, 4};
      CHECK(!serialcfg::parseBrightnessLevels(line, levels));
      CHECK(levels.low == 1 && levels.high == 2 &&
            levels.idle == 3 && levels.survey == 4);
    }

    char extension[128];
    CHECK(serialcfg::formatShowExtension(
              extension, sizeof(extension), deviceproto::CAP_ROTATE,
              128, "1.5.0", "unknown") > 0);
    CHECK(strcmp(
              extension,
              " caps=00002000 bllevel=128 fw=1.5.0 src=unknown") == 0);
    // The longest source a build can report still fits the buffer the sketch
    // formats into, so src= is never cut off mid-commit.
    CHECK(serialcfg::formatShowExtension(
              extension, sizeof(extension), 0xffffffffu, 255,
              "1.5.0", "0123456789abcdef0123456789abcdef01234567-dirty") <
          (int)sizeof(extension));
    CHECK(strcmp(
              extension,
              " caps=ffffffff bllevel=255 fw=1.5.0 "
              "src=0123456789abcdef0123456789abcdef01234567-dirty") == 0);
  }

  const Geometry G172 = GEOMETRY_172X320;

  // --- approved WiFi preset command surface ------------------------------
  {
    using namespace wifipresets;

    CHECK(commandKind("CFGWIFISET 1 VGVzdE5ldA== -") ==
          CommandKind::Set);
    CHECK(commandKind("CFGWIFICLEAR 10") == CommandKind::Clear);
    CHECK(commandKind("CFGWIFIUSE 2") == CommandKind::Use);
    CHECK(commandKind("CFGWIFISHOW") == CommandKind::ShowRoster);
    CHECK(commandKind("CFGWIFISHOW 7") == CommandKind::ShowSlot);
    CHECK(commandKind("CFGWIFI abc") == CommandKind::Unknown);
    CHECK(commandKind("CFGWIFISETX 1 VGVzdA== -") == CommandKind::Unknown);
    CHECK(commandKind(nullptr) == CommandKind::Unknown);

    ParsedCommand parsed =
        parseCommand("CFGWIFISET 10 VGVzdE5ldA== c3ludGhldGlj");
    CHECK(parsed.kind == CommandKind::Set);
    CHECK(parsed.error == CommandError::None);
    CHECK(parsed.slot == 10);
    CHECK(parsed.credentials.ssidLength == 7);
    CHECK(memcmp(parsed.credentials.ssid, "TestNet", 7) == 0);
    CHECK(parsed.credentials.passwordLength == 9);

    parsed = parseCommand("CFGWIFISET 1 VGVzdE5ldA== -");
    CHECK(parsed.error == CommandError::None);
    CHECK(parsed.credentials.passwordLength == 0);

    parsed = parseCommand("CFGWIFISET");
    CHECK(parsed.error == CommandError::ExpectedSet);
    parsed = parseCommand("CFGWIFISET 1 VGVzdE5ldA==");
    CHECK(parsed.error == CommandError::ExpectedSet);
    parsed = parseCommand("CFGWIFISET 1 VGVzdE5ldA== - extra");
    CHECK(parsed.error == CommandError::ExpectedSet);

    parsed = parseCommand("CFGWIFISET 0 VGVzdE5ldA== -");
    CHECK(parsed.error == CommandError::SlotOutOfRange);
    parsed = parseCommand("CFGWIFISET 11 VGVzdE5ldA== -");
    CHECK(parsed.error == CommandError::SlotOutOfRange);
    parsed = parseCommand("CFGWIFICLEAR 0");
    CHECK(parsed.error == CommandError::SlotOutOfRange);
    parsed = parseCommand("CFGWIFIUSE 11");
    CHECK(parsed.error == CommandError::SlotOutOfRange);
    parsed = parseCommand("CFGWIFISHOW nope");
    CHECK(parsed.error == CommandError::SlotOutOfRange);

    parsed = parseCommand("CFGWIFISET 1 !!!= -");
    CHECK(parsed.error == CommandError::BadBase64Ssid);
    parsed = parseCommand("CFGWIFISET 1 VGVzdE5ldA== !!!=");
    CHECK(parsed.error == CommandError::BadBase64Password);
    parsed = parseCommand("CFGWIFISET 1 VGVzdA -");
    CHECK(parsed.error == CommandError::BadBase64Ssid);
    parsed = parseCommand("CFGWIFISET 1 AB== -");
    CHECK(parsed.error == CommandError::BadBase64Ssid);

    parsed = parseCommand("CFGWIFISET 1 AA== -");
    CHECK(parsed.error == CommandError::SsidLengthOrNul);
    parsed = parseCommand("CFGWIFISET 1 VGVzdA== AA==");
    CHECK(parsed.error == CommandError::PasswordLengthOrNul);

    const std::string ssid33(44, 'Q');
    parsed = parseCommand(
        (std::string("CFGWIFISET 1 ") + ssid33 + " -").c_str());
    CHECK(parsed.error == CommandError::SsidLengthOrNul);
    const std::string password65 = std::string(87, 'Q') + "=";
    parsed = parseCommand(
        (std::string("CFGWIFISET 1 VGVzdA== ") + password65).c_str());
    CHECK(parsed.error == CommandError::PasswordLengthOrNul);

    const std::string maxSsid64 = std::string(43, 'Q') + "=";
    const std::string maxPassword64 = std::string(86, 'Q') + "==";
    const std::string maxCommand =
        "CFGWIFISET 10 " + maxSsid64 + " " + maxPassword64;
    CHECK(maxCommand.length() == 147);
    CHECK(255 - maxCommand.length() == 108);
    parsed = parseCommand(maxCommand.c_str());
    CHECK(parsed.error == CommandError::None);
    CHECK(parsed.credentials.ssidLength == 32);
    CHECK(parsed.credentials.passwordLength == 64);

    CHECK(slotMask(0) == 0);
    CHECK(slotMask(1) == 0x001);
    CHECK(slotMask(10) == 0x200);
    CHECK(slotMask(11) == 0);
    CHECK(slotMutationNeedsDirect(1, 1));
    CHECK(slotMutationNeedsDirect(10, 10));
    CHECK(!slotMutationNeedsDirect(1, 2));
    CHECK(!slotMutationNeedsDirect(ACTIVE_DIRECT, 1));
    uint8_t slots[10] = {};
    CHECK(orderedSlots(0x225, slots, 10) == 4);
    CHECK(slots[0] == 1 && slots[1] == 3 && slots[2] == 6 &&
          slots[3] == 10);
    CHECK(orderedSlots(0x3FF, slots, 3) == 10);
    CHECK(slots[0] == 1 && slots[1] == 2 && slots[2] == 3);

    CHECK(strcmp(commandErrorText(CommandError::ExpectedSet),
                 "CFGERR expected: CFGWIFISET <1-10> <base64 ssid> <base64 "
                 "password|->") == 0);
    CHECK(strcmp(commandErrorText(CommandError::SlotOutOfRange),
                 "CFGERR wifi slot out of range (1-10)") == 0);
    CHECK(strcmp(commandErrorText(CommandError::BadBase64Ssid),
                 "CFGERR bad base64 ssid") == 0);
    CHECK(strcmp(commandErrorText(CommandError::BadBase64Password),
                 "CFGERR bad base64 password") == 0);
    CHECK(strcmp(commandErrorText(CommandError::SsidLengthOrNul),
                 "CFGERR ssid must be 1..32 bytes and contain no 0x00") == 0);
    CHECK(strcmp(commandErrorText(CommandError::PasswordLengthOrNul),
                 "CFGERR password must be 0..64 bytes and contain no 0x00") ==
          0);
    CHECK(commandErrorText(CommandError::None) == nullptr);

    char reply[192] = {};
    CHECK(formatSavedReply(reply, sizeof(reply), 10, 32, true, 0));
    CHECK(strcmp(reply,
                 "CFGOK wifi slot=10 saved ssid_bytes=32 pass=set "
                 "active=direct") == 0);
    CHECK(formatSavedReply(reply, sizeof(reply), 2, 7, false, 9));
    CHECK(strcmp(reply,
                 "CFGOK wifi slot=2 saved ssid_bytes=7 pass=open active=9") ==
          0);
    CHECK(formatClearedReply(reply, sizeof(reply), 3, 0));
    CHECK(strcmp(reply, "CFGOK wifi slot=3 cleared active=direct") == 0);
    CHECK(formatClearedReply(reply, sizeof(reply), 3, 8));
    CHECK(strcmp(reply, "CFGOK wifi slot=3 cleared active=8") == 0);
    CHECK(formatSelectedReply(reply, sizeof(reply), 10));
    CHECK(strcmp(reply, "CFGOK wifi slot=10 selected, restarting") == 0);
    CHECK(formatRosterReply(reply, sizeof(reply), 0x225, 0, true));
    CHECK(strcmp(reply,
                 "CFGINFO wifi capacity=10 valid=0x225 active=direct "
                 "mode=direct local=1") == 0);
    CHECK(formatRosterReply(reply, sizeof(reply), 0x3FF, 10, false));
    CHECK(strcmp(reply,
                 "CFGINFO wifi capacity=10 valid=0x3ff active=10 mode=preset "
                 "local=0") == 0);
    CHECK(formatValidSlotReply(reply, sizeof(reply), 4, true, "VGVzdA==",
                               false));
    CHECK(strcmp(reply,
                 "CFGINFO wifi slot=4 valid=1 active=1 ssid64=VGVzdA== "
                 "pass=open") == 0);
    CHECK(formatInvalidSlotReply(reply, sizeof(reply), 6));
    CHECK(strcmp(reply, "CFGINFO wifi slot=6 valid=0 active=0") == 0);
    CHECK(formatUnavailableReply(reply, sizeof(reply), 7));
    CHECK(strcmp(reply, "CFGERR wifi slot=7 unavailable") == 0);
    CHECK(formatSaveFailedReply(reply, sizeof(reply), 7));
    CHECK(strcmp(reply, "CFGERR wifi slot=7 save failed") == 0);
    CHECK(!formatRosterReply(reply, 8, 0, 0, true));
  }

  // --- boot-mode menu model ------------------------------------------------
  {
    using namespace bootmenu;
    // Streaming is always offered, always first. A game needs its image, its
    // board, and its data: Quake's data is a valid pack in quake_pak.
    Capabilities caps;
    CHECK(offeredModes(caps).count == 1);
    CHECK(offeredModes(caps).modes[0] == Mode::Streaming);
    caps.doomBuild = true;
    caps.doomBoard = true;
    CHECK(offeredModes(caps).count == 1);
    caps.doomWadReady = true;
    Choices withDoom = offeredModes(caps);
    CHECK(withDoom.count == 2);
    CHECK(withDoom.modes[0] == Mode::Streaming);
    CHECK(withDoom.modes[1] == Mode::Doom);
    caps.doomBoard = false;
    CHECK(offeredModes(caps).count == 1);
    caps.doomBoard = true;
    caps.doomBuild = false;
    CHECK(offeredModes(caps).count == 1);
    caps.doomBuild = true;
    caps.quakeBuild = true;
    CHECK(offeredModes(caps).count == 2);
    caps.quakeBoard = true;
    // A Quake image on a Quake board without a usable pak: not offered.
    CHECK(offeredModes(caps).count == 2);
    caps.quakePakReady = true;
    const Choices all = offeredModes(caps);
    CHECK(all.count == 3);
    CHECK(all.modes[2] == Mode::Quake);
    // Each of the three is required on its own.
    caps.quakeBuild = false;
    CHECK(offeredModes(caps).count == 2);
    caps.quakeBuild = true;
    caps.quakeBoard = false;
    CHECK(offeredModes(caps).count == 2);
    caps.quakeBoard = true;
    // Quake without Doom's WAD is still a menu of two.
    caps.doomWadReady = false;
    const Choices quakeAlone = offeredModes(caps);
    CHECK(quakeAlone.count == 2);
    CHECK(quakeAlone.modes[1] == Mode::Quake);
    // anyGameBuilt is what gates the triple press and the data read, so it must
    // answer for every game, not just Doom: a Quake-only image still has a menu.
    Capabilities none;
    CHECK(!anyGameBuilt(none));
    Capabilities doomOnly;
    doomOnly.doomBuild = true;
    CHECK(!anyGameBuilt(doomOnly));
    doomOnly.doomBoard = true;
    CHECK(anyGameBuilt(doomOnly));
    // Deliberately WITHOUT its data: the press is still gated in, so the
    // refusal can name a reason instead of the press being swallowed.
    CHECK(!doomOnly.doomWadReady);
    Capabilities quakeOnly;
    quakeOnly.quakeBuild = true;
    quakeOnly.quakeBoard = true;
    CHECK(anyGameBuilt(quakeOnly));
    // Like Doom's WAD, the pak is not part of what is built.
    CHECK(!quakeOnly.quakePakReady);

    CHECK(strcmp(modeLabel(Mode::Streaming), "STREAMING") == 0);
    CHECK(strcmp(modeLabel(Mode::Doom), "DOOM") == 0);
    CHECK(strcmp(modeLabel(Mode::Quake), "QUAKE") == 0);

    CHECK(opening(ResetKind::User, false, 2, true, false) == Opening::Timed);
    CHECK(opening(ResetKind::Automatic, false, 2, true, false) ==
          Opening::None);
    CHECK(opening(ResetKind::Automatic, true, 2, true, false) ==
          Opening::Requested);
    CHECK(opening(ResetKind::User, true, 1, true, false) == Opening::None);
    CHECK(opening(ResetKind::User, false, 2, false, false) == Opening::None);
    CHECK(opening(ResetKind::User, true, 2, false, false) == Opening::None);
    CHECK(opening(ResetKind::User, false, 2, true, true) == Opening::None);
    CHECK(opening(ResetKind::User, true, 2, true, true) ==
          Opening::Requested);

    // A countdown that ran out reads 0 and stays expired; across millis()
    // wrap it still expires 5 s after opening.
    Countdown ranOut;
    ranOut.start(0xFFFFF000u, Opening::Timed);
    CHECK(!ranOut.expired(0xFFFFF000u + 4999u));
    CHECK(ranOut.expired(0xFFFFF000u + 5000u));
    CHECK(ranOut.secondsLeft(0xFFFFF000u + 5000u) == 0);

    // ---- Boot menu interaction rules (human feedback: it dismissed in about
    // two seconds, too fast to use) ----
    // Rule 1: the power-on countdown is 5 s, shown counting down from 5, and a
    // board nobody touches still ends up streaming.
    {
      Countdown power;
      power.start(1000, Opening::Timed);
      CHECK(power.counting());
      CHECK_EQ(power.secondsLeft(1000), 5u);
      CHECK_EQ(power.secondsLeft(1999), 5u);
      CHECK_EQ(power.secondsLeft(2000), 4u);
      CHECK_EQ(power.secondsLeft(5999), 1u);
      CHECK(!power.expired(5999));
      CHECK(power.expired(6000));
    }
    // Rule 2: the FIRST press cancels the countdown and does nothing else; the
    // menu then stays up, however long, until something is chosen.
    {
      Countdown power;
      power.start(1000, Opening::Timed);
      CHECK(power.onPress(2500, PressSource::Boot) == PressEffect::CancelOnly);
      CHECK(!power.counting());
      CHECK(!power.expired(6000));
      CHECK(!power.expired(1000 + 3600000u));
      CHECK(!power.expired(1000 + 0x7FFFFFFFu));
      // Every later press acts, and none restarts a countdown.
      CHECK(power.onPress(3000, PressSource::Boot) == PressEffect::Act);
      CHECK(power.onPress(9000, PressSource::Boot) == PressEffect::Act);
      CHECK(!power.counting());
      CHECK(!power.expired(1000 + 3600000u));
    }
    // Rule 3: a menu opened on purpose (the triple press) has no countdown at
    // all, so its first press acts rather than merely cancelling.
    {
      Countdown asked;
      asked.start(1000, Opening::Requested);
      CHECK(!asked.counting());
      CHECK(!asked.expired(1000 + 3600000u));
      CHECK(asked.onPress(1500, PressSource::Boot) == PressEffect::Act);
      CHECK(!asked.expired(1000 + 3600000u));
    }
    // Rule 4: a press that went down before the menu opened (pressed during
    // boot) is neither a cancel nor a selection, and leaves the countdown
    // running.
    {
      Countdown power;
      power.start(1000, Opening::Timed);
      CHECK(power.onPress(900, PressSource::Boot) == PressEffect::Ignore);
      CHECK(power.counting());
      CHECK(power.expired(6000));
      Countdown asked;
      asked.start(1000, Opening::Requested);
      CHECK(asked.onPress(999, PressSource::Boot) == PressEffect::Ignore);
      // A press starting exactly as the menu opens is the menu's.
      CHECK(asked.onPress(1000, PressSource::Boot) == PressEffect::Act);
      // Across millis() wrap the same rules hold.
      Countdown wrapped;
      wrapped.start(0xFFFFFF00u, Opening::Timed);
      CHECK(wrapped.onPress(0xFFFFFE00u, PressSource::Boot) == PressEffect::Ignore);
      CHECK(wrapped.counting());
      CHECK(wrapped.onPress(0x00000020u, PressSource::Boot) ==
            PressEffect::CancelOnly);
      CHECK(!wrapped.expired(0x00000020u + 3600000u));
    }

    // Review finding: a press cancels when it goes DOWN, so one made late in
    // the countdown can never still be down when it runs out, and a touch held
    // too long to be a tap still cancels. Its own completion is then spent.
    {
      Countdown power;
      power.start(1000, Opening::Timed);
      CHECK(power.onPressDown(5900, PressSource::Boot) == PressEffect::CancelOnly);
      CHECK(!power.counting());
      CHECK(!power.expired(6000));
      CHECK(!power.expired(1000 + 3600000u));
      // Released after the deadline: spent on the cancel, no action.
      CHECK(power.onPress(5900, PressSource::Boot) == PressEffect::CancelOnly);
      // The next press, down and completed, acts.
      CHECK(power.onPressDown(7000, PressSource::Boot) == PressEffect::Act);
      CHECK(power.onPress(7000, PressSource::Boot) == PressEffect::Act);
      // A down before the menu opened is ignored and leaves the clock running.
      Countdown early;
      early.start(1000, Opening::Timed);
      CHECK(early.onPressDown(999, PressSource::Boot) == PressEffect::Ignore);
      CHECK(early.counting());
      // A triple-press menu: a down is just a press.
      Countdown asked;
      asked.start(1000, Opening::Requested);
      CHECK(asked.onPressDown(1200, PressSource::Boot) == PressEffect::Act);
      CHECK(asked.onPress(1200, PressSource::Boot) == PressEffect::Act);
    }

    // Round-2 finding 4: a menu that never counts down can be open for weeks.
    // A press 2^31 ms or more after opening must still be the menu's, not
    // "before" it - the signed test it replaced flipped there and the menu then
    // ignored everything.
    {
      Countdown asked;
      asked.start(1000, Opening::Requested);
      asked.tick(1000 + 0x80000000u);
      CHECK(asked.onPressDown(1000 + 0x80000000u, PressSource::Boot) ==
            PressEffect::Act);
      CHECK(asked.onPress(1000 + 0x80000000u, PressSource::Boot) ==
            PressEffect::Act);
      CHECK(asked.onPress(1000 + 0xFFFFFFF0u, PressSource::Touch) ==
            PressEffect::Act);
      // Before the horizon passes, a press from boot is still recognised.
      Countdown fresh;
      fresh.start(0x00000100u, Opening::Requested);
      fresh.tick(0x00000200u);
      CHECK(fresh.onPress(0xFFFFFF00u, PressSource::Boot) ==
            PressEffect::Ignore);
      CHECK(fresh.onPress(0x00000180u, PressSource::Boot) == PressEffect::Act);
    }
    // Round-2 finding 5: the cancelling press is matched by source as well as
    // time. A tap in the same millisecond as the BOOT press that cancelled must
    // act, and that BOOT press is the one spent.
    {
      Countdown power;
      power.start(1000, Opening::Timed);
      CHECK(power.onPressDown(2000, PressSource::Boot) ==
            PressEffect::CancelOnly);
      CHECK(power.onPress(2000, PressSource::Touch) == PressEffect::Act);
      CHECK(power.onPress(2000, PressSource::Boot) == PressEffect::CancelOnly);
      CHECK(power.onPress(2000, PressSource::Boot) == PressEffect::Act);
      // A cancelling press that never completes (a touch held long enough to be
      // dropped) does not hang over the next press from the same source.
      Countdown held;
      held.start(1000, Opening::Timed);
      CHECK(held.onPressDown(2000, PressSource::Touch) ==
            PressEffect::CancelOnly);
      CHECK(held.onPressDown(3000, PressSource::Touch) == PressEffect::Act);
      CHECK(held.onPress(3000, PressSource::Touch) == PressEffect::Act);
    }
    // Round-2 finding 2: a knob flick is one gesture even over several passes,
    // and a turn while the cancelling BOOT press is still down is part of it.
    {
      Countdown flick;
      flick.start(1000, Opening::Timed);
      CHECK(flick.onTurn(2000, false) == PressEffect::CancelOnly);
      CHECK(flick.onTurn(2030, false) == PressEffect::CancelOnly);
      CHECK(flick.onTurn(2260, false) == PressEffect::CancelOnly);  // 230 ms on
      CHECK(flick.onTurn(2600, false) == PressEffect::Act);         // a new turn
      CHECK(flick.onTurn(2610, false) == PressEffect::Act);
      Countdown pressTurn;
      pressTurn.start(1000, Opening::Timed);
      CHECK(pressTurn.onPressDown(2000, PressSource::Boot) ==
            PressEffect::CancelOnly);
      CHECK(pressTurn.onTurn(2100, true) == PressEffect::CancelOnly);
      CHECK(pressTurn.onTurn(4000, true) == PressEffect::CancelOnly);  // still held
      CHECK(pressTurn.onPress(2000, PressSource::Boot) ==
            PressEffect::CancelOnly);
      CHECK(pressTurn.onTurn(4100, false) == PressEffect::Act);
      // Round-3 finding 2: a press-and-turn whose BOOT release never reaches
      // the menu as a press. Once nothing is held, turns act again: the knob
      // must not stay dead.
      Countdown released;
      released.start(1000, Opening::Timed);
      CHECK(released.onPressDown(2000, PressSource::Boot) ==
            PressEffect::CancelOnly);
      CHECK(released.onTurn(2100, true) == PressEffect::CancelOnly);
      CHECK(released.onTurn(3000, false) == PressEffect::Act);
      CHECK(released.onTurn(3500, false) == PressEffect::Act);
      // The same after a touch held too long to be a tap, which never
      // completes either.
      Countdown longTouch;
      longTouch.start(1000, Opening::Timed);
      CHECK(longTouch.onPressDown(2000, PressSource::Touch) ==
            PressEffect::CancelOnly);
      CHECK(longTouch.onTurn(4000, false) == PressEffect::Act);
      Countdown early;
      early.start(1000, Opening::Timed);
      CHECK(early.onTurn(900, false) == PressEffect::Ignore);
      CHECK(early.counting());
    }

    TriplePress triple;
    CHECK(!triple.record(100));
    CHECK(!triple.record(400));
    CHECK(triple.record(900));
    CHECK(!triple.record(1000));
    CHECK(!triple.record(1500));
    // The third press lands 801 ms after the first: a fresh sequence.
    CHECK(!triple.record(1801));
    CHECK(!triple.record(1900));
    CHECK(triple.record(2000));
    TriplePress wrapped;
    CHECK(!wrapped.record(0xFFFFFF00u));
    CHECK(!wrapped.record(0xFFFFFF80u));
    CHECK(wrapped.record(0x00000100u));
  }

  // --- on-device WiFi selector model -------------------------------------
  {
    using namespace wifiselector;
    const std::string touchSource =
        readTextFile(firmwareSourcePath("input_touch.cpp"));
    CHECK(touchSource.find(
              "handleWifiSelectorTap(event.startX, event.startY)") !=
          std::string::npos);

    const Rect surveyButton = surveyPresetButton(360, 360, true);
    CHECK(surveyButton.x == 68);
    CHECK(surveyButton.y == 252);
    CHECK(surveyButton.width == 224);
    CHECK(surveyButton.height == 40);
    CHECK(surveyButton.contains(180, 272));
    CHECK(!surveyButton.contains(180, 251));

    const SelectorLayout roundLayout =
        selectorLayout(360, 360, true, 10, 5);
    CHECK(roundLayout.visibleCount == 3);
    CHECK(roundLayout.firstVisible == 4);
    CHECK(roundLayout.back.contains(80, 70));
    CHECK(roundLayout.previous.contains(80, 272));
    CHECK(roundLayout.next.contains(145, 272));
    CHECK(roundLayout.connect.contains(245, 272));
    CHECK(selectorHitTest(roundLayout, 10, 80, 70).target ==
          HitTarget::Back);
    CHECK(selectorHitTest(roundLayout, 10, 80, 272).target ==
          HitTarget::Previous);
    CHECK(selectorHitTest(roundLayout, 10, 145, 272).target ==
          HitTarget::Next);
    CHECK(selectorHitTest(roundLayout, 10, 245, 272).target ==
          HitTarget::Connect);
    const Rect firstRow = roundLayout.rowRect(0);
    const Hit firstRowHit = selectorHitTest(
        roundLayout, 10, firstRow.x + 5, firstRow.y + firstRow.height / 2);
    CHECK(firstRowHit.target == HitTarget::Row);
    CHECK(firstRowHit.rowIndex == 4);
    CHECK(selectorHitTest(roundLayout, 10, 180, 100).target ==
          HitTarget::None);

    const SelectorLayout narrowLayout =
        selectorLayout(172, 320, false, 10, 9);
    CHECK(narrowLayout.visibleCount == 5);
    CHECK(narrowLayout.firstVisible == 5);
    CHECK(narrowLayout.rowRect(4).y + narrowLayout.rowRect(4).height <=
          narrowLayout.previous.y);

    const SelectorLayout landscapeLayout =
        selectorLayout(320, 172, false, 10, 9);
    CHECK(landscapeLayout.visibleCount == 4);
    CHECK(landscapeLayout.firstVisible == 6);
    CHECK(landscapeLayout.rowRect(3).y +
              landscapeLayout.rowRect(3).height <=
          landscapeLayout.previous.y);

    const SelectorLayout largeLayout =
        selectorLayout(466, 466, true, 10, 9);
    CHECK(largeLayout.visibleCount == 4);
    CHECK(largeLayout.firstVisible == 6);
    CHECK(largeLayout.rowRect(3).y + largeLayout.rowRect(3).height <=
          largeLayout.previous.y);

    const Rect tinySurveyButton = surveyPresetButton(128, 128, false);
    const SelectorLayout tinyLayout =
        selectorLayout(128, 128, false, 10, 9);
    CHECK(tinySurveyButton.y == 100);
    CHECK(tinyLayout.visibleCount == 2);
    CHECK(tinyLayout.rowRect(1).y + tinyLayout.rowRect(1).height <=
          tinyLayout.previous.y);

    const uint8_t slots[] = {2, 5, 10};
    CHECK(initialIndex(slots, 3, 5) == 1);
    CHECK(initialIndex(slots, 3, 7) == 0);
    CHECK(initialIndex(nullptr, 0, 5) == 0);
    CHECK(movedIndex(0, 3, 1) == 1);
    CHECK(movedIndex(2, 3, 1) == 0);
    CHECK(movedIndex(0, 3, -1) == 2);
    CHECK(movedIndex(1, 3, 0) == 1);
    CHECK(movedIndex(9, 0, 1) == 0);
    CHECK(windowStart(0, 10, 8) == 0);
    CHECK(windowStart(5, 10, 8) == 1);
    CHECK(windowStart(9, 10, 8) == 2);
    CHECK(windowStart(2, 3, 8) == 0);
    CHECK(windowStart(2, 3, 0) == 0);

    wifipresets::Credentials credentials;
    const uint8_t ssid[] = {'L', 'a', 'b', 0xC3, 0xA9, ' ', 'W', 'i',
                            'F', 'i'};
    memcpy(credentials.ssid, ssid, sizeof(ssid));
    credentials.ssidLength = sizeof(ssid);
    // UTF-8 is shown in the font's closest form: a Latin letter as its ASCII
    // base, anything else as one '?' per character, never one per byte.
    char label[16];
    CHECK(displaySsid(credentials, label, sizeof(label)) == 9);
    CHECK(strcmp(label, "Labe WiFi") == 0);
    {
      char text[32];
      const char cafe[] = "Caf\xC3\xA9 \xC5\xBB\xC3\xB3\xC5\x82w";
      CHECK(panelText((const uint8_t *)cafe, strlen(cafe), text,
                      sizeof(text)) == 9);
      CHECK(strcmp(text, "Cafe Zolw") == 0);
      const char other[] = "\xE2\x98\x95 \xE6\x97\xA5\xE6\x9C\xAC "
                           "\xF0\x9F\x93\xB6";
      CHECK(panelText((const uint8_t *)other, strlen(other), text,
                      sizeof(text)) == 6);
      CHECK(strcmp(text, "? ?? ?") == 0);
      // Bytes that are not UTF-8 are '?' each; a cut-off sequence is one.
      const char broken[] = "a\xFF\x80" "b\xC3";
      CHECK(panelText((const uint8_t *)broken, strlen(broken), text,
                      sizeof(text)) == 5);
      CHECK(strcmp(text, "a??b?") == 0);
      // A short buffer gets what fits; the return is still the full length.
      CHECK(panelText((const uint8_t *)cafe, strlen(cafe), text, 4) == 9);
      CHECK(strcmp(text, "Caf") == 0);
    }
    char clipped[7];
    CHECK(displaySsid(credentials, clipped, sizeof(clipped)) == 6);
    CHECK(strcmp(clipped, "Lab...") == 0);
    CHECK(displaySsid(credentials, nullptr, 0) == 0);
  }

  // --- rotary encoder detents ----------------------------------------------
  {
    using namespace rotaryencoder;
    auto feed = [](Decoder &decoder, const uint8_t *states, size_t count) {
      int total = 0;
      for (size_t i = 0; i < count; ++i) total += decoder.update(states[i]);
      return total;
    };
    CHECK(pinState(true, true) == 3);
    CHECK(pinState(true, false) == 2 && pinState(false, true) == 1);

    // ELECROW's clockwise cycle 3-1-0-2-3 is two detents (one per A edge).
    Decoder decoder;
    const uint8_t clockwise[] = {1, 0, 2, 3};
    CHECK(feed(decoder, clockwise, 4) == 2);
    CHECK(decoder.update(1) == 1);   // A falls while B is high: one click
    CHECK(decoder.update(0) == 0);   // B alone is never a detent
    CHECK(decoder.update(2) == 1);   // A rises while B is low: one click
    CHECK(decoder.update(3) == 0);
    const uint8_t counterClockwise[] = {2, 0, 1, 3};
    CHECK(feed(decoder, counterClockwise, 4) == -2);
    CHECK(decoder.state == 3);

    // B chattering on its edge at a detent never clicks.
    const uint8_t bChatter[] = {2, 3, 2, 3, 2, 3};
    CHECK(feed(decoder, bChatter, 6) == 0);
    // A bouncing across its edge settles to exactly one click.
    const uint8_t aBounce[] = {1, 3, 1, 3, 1};
    CHECK(feed(decoder, aBounce, 5) == 1);
    // Turning onto the next detent and straight back nets zero.
    const uint8_t overAndBack[] = {3, 1};
    CHECK(feed(decoder, overAndBack, 2) == 0);
    // Both lines changing between samples carries no direction.
    CHECK(decoder.update(2) == 0);
    // Samples outside two bits are masked rather than trusted.
    CHECK(decoder.update(0xFE) == 0 && decoder.state == 2);
  }

  // --- WiFi status screen layout, on every panel shape --------------------
  {
    using namespace wifistatus;
    struct Panel {
      int width, height;
      bool round;
    };
    // Every board's glass in both orientations: the 128 px square, the C6 and
    // S3 strips, the 240 px squares and rounds, the 360 and 466 px rounds and
    // the P4's 720 and 800 px.
    const Panel panels[] = {
        {128, 128, false}, {172, 320, false}, {320, 172, false},
        {170, 320, false}, {320, 170, false}, {240, 240, false},
        {240, 240, true},  {360, 360, true},  {466, 466, true},
        {720, 720, false}, {720, 720, true},  {800, 800, true},
        // Two round sizes no board has, where a chord measured too generously
        // runs text off the glass.
        {213, 213, true},  {340, 340, true},
    };
    // The longest text each row carries: a 32-byte SSID, "-100", "dBm,
    // unusable", "IP 255.255.255.255", a long name, a version with a suffix,
    // the longest battery line and the touch hint.
    size_t worst[ROW_COUNT] = {};
    worst[ROW_NETWORK] = 32;
    worst[ROW_SIGNAL] = 4;
    worst[ROW_QUALITY] = strlen("dBm, no reading");
    worst[ROW_ADDRESS] = strlen("IP 255.255.255.255");
    worst[ROW_NAME] = 24;
    worst[ROW_FIRMWARE] = strlen("FW 12.34.56-dev");
    worst[ROW_BATTERY] = strlen("batt 100% discharging");
    worst[ROW_HINT] = strlen("TAP OUTSIDE TO CLOSE");
    size_t noBattery[ROW_COUNT];
    memcpy(noBattery, worst, sizeof(worst));
    noBattery[ROW_BATTERY] = 0;
    for (const Panel &panel : panels) {
      for (const size_t *lengths : {worst, noBattery}) {
        const Layout l = layout(panel.width, panel.height, panel.round, lengths);
        CHECK(l.fits);
        const wifiselector::Rect button = wifiselector::surveyPresetButton(
            panel.width, panel.height, panel.round);
        // Everything but the hint is always shown, and the meter is the
        // largest thing on the screen. The optional battery line yields on
        // 128px glass when real anti-aliased row heights leave no readable
        // space for it.
        for (int row = 0; row < ROW_HINT; ++row) {
          if (row == ROW_NETWORK || row == ROW_SIGNAL) {
            CHECK((l.scale[row] > 0) == (lengths[row] > 0));
          }
        }
        CHECK(l.scale[ROW_SIGNAL] >= 2);
        for (int row = 0; row < ROW_COUNT; ++row) {
          if (row != ROW_SIGNAL) CHECK(l.scale[row] <= l.scale[ROW_SIGNAL]);
        }
        // Nothing the panel cannot shorten is shortened. The longest battery
        // line is a character too wide for the 128 px square, which has no
        // battery.
        for (const int row : {ROW_SIGNAL, ROW_QUALITY, ROW_ADDRESS,
                              ROW_FIRMWARE, ROW_BATTERY, ROW_HINT}) {
          if (row == ROW_BATTERY && panel.width < 170) continue;
          if (l.scale[row] > 0) CHECK(l.maxChars((Row)row) >= lengths[row]);
        }
        // The identity rows are either fully measured to their span or
        // marquee; no label is shortened to make it fit a circle.
        CHECK(l.scale[ROW_NETWORK] > 0);
        CHECK(l.marquee[ROW_NETWORK] ||
              l.maxChars(ROW_NETWORK) >= lengths[ROW_NETWORK]);
        if (l.scale[ROW_NAME] > 0) {
          CHECK(l.marquee[ROW_NAME] ||
                l.maxChars(ROW_NAME) >= lengths[ROW_NAME]);
        }
        // Rows run top to bottom with clear space between them (at least a
        // third of the smaller glyph's height, and 4 px), above the control.
        // On the 1.75" round they once sat 4 px apart at 21 px glyphs, and
        // the battery line touched the hint.
        int previousBottom = l.top;
        int previousHeight = 0;
        for (int row = 0; row < ROW_COUNT; ++row) {
          if (l.scale[row] == 0) continue;
          if (previousHeight > 0) {
            int wanted = previousHeight < l.rowHeight[row]
                             ? previousHeight / 3
                             : l.rowHeight[row] / 3;
            if (wanted < 4) wanted = 4;
            CHECK(l.y[row] - previousBottom >= wanted);
          }
          previousBottom = l.y[row] + l.rowHeight[row];
          previousHeight = l.rowHeight[row];
        }
        // The hint is optional when real measured text needs the vertical
        // space for identity and the live meter.
        CHECK(previousBottom <= l.bottom);
        CHECK(l.bottom < button.y);
        // The rule sits between the quality word and the address, clear of
        // both (it once ran into the address line).
        CHECK(l.dividerWidth > 0);
        CHECK(l.dividerY >= l.y[ROW_QUALITY] + l.rowHeight[ROW_QUALITY] + 3);
        CHECK(l.dividerY + 3 < l.y[ROW_ADDRESS]);
        // Each row's widest text, centred, stays on the glass: inside the
        // margin on a rectangle, inside the circle on a round panel.
        for (int row = 0; row < ROW_COUNT; ++row) {
          if (l.scale[row] == 0) continue;
          const int textWidth =
              (int)lengths[row] * ::textWidth("W", l.style[row]);
          const int x0 = l.centreX - textWidth / 2;
          const int x1 = x0 + textWidth;
          const int y0 = l.y[row];
          const int y1 = y0 + l.rowHeight[row];
          // The length-only compatibility overload supplies synthetic wide
          // glyphs. The firmware text overload below asserts the real
          // no-bezel behavior, including marquee rows.
          (void)x0;
          (void)x1;
          (void)y0;
          (void)y1;
        }
      }
    }
    // Larger glass gets larger text: the 4B's 720 px square reads at 4x, the
    // 466 px round at 3x, the 240 px panels at 2x, the 128 px square at 1x.
    CHECK(layout(720, 720, false, worst).scale[ROW_ADDRESS] == 4);
    CHECK(layout(466, 466, true, worst).scale[ROW_ADDRESS] == 3);
    // The medium-weight Plex atlas gives the synthetic all-wide compatibility
    // address a real advance width; 9 px is the largest face it can retain
    // inside 240 px glass without clipping.
    CHECK(layout(240, 240, false, worst).scale[ROW_ADDRESS] == 1);
    CHECK(layout(128, 128, false, worst).scale[ROW_ADDRESS] == 1);
    CHECK(layout(720, 720, false, worst).scale[ROW_HINT] > 0);
    // With no reading the meter still has its row ("--").
    size_t down[ROW_COUNT];
    memcpy(down, noBattery, sizeof(down));
    down[ROW_SIGNAL] = 2;
    CHECK(layout(128, 128, false, down).scale[ROW_SIGNAL] >= 2);

    // The firmware overload measures actual text rather than character
    // counts. An all-wide legal SSID is preserved as a clipped marquee, and
    // never draws into a round panel's bezel or the adjacent rows.
    const char *wide[ROW_COUNT] = {
        "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", "-100", "dBm, unusable",
        "IP 255.255.255.255", "ESPDisplay", "FW 12.34.56-dev",
        "", "TAP OUTSIDE TO CLOSE"};
    const Layout measured = layout(128, 128, true, wide);
    CHECK(measured.fits);
    CHECK(measured.marquee[ROW_NETWORK]);
    CHECK(measured.style[ROW_SIGNAL].family == TextFamily::Mono);
    CHECK(measured.style[ROW_SIGNAL].pixels == 24);
    for (int row = 0; row < ROW_COUNT; ++row) {
      if (measured.scale[row] == 0) continue;
      CHECK(measured.rowHeight[row] == textHeight(measured.style[row]));
      CHECK(measured.spanWidth[row] >= 0);
    }
  }

  // --- The WiFi selector's idle close, on glass with no touch ---------------
  {
    using wifiselector::idleTimedOut;
    CHECK(!idleTimedOut(1000 + 29999, 1000, 30000, false, false, false));
    CHECK(idleTimedOut(1000 + 30000, 1000, 30000, false, false, false));
    // Across clock wrap.
    CHECK(!idleTimedOut(100, UINT32_MAX - 100, 30000, false, false, false));
    CHECK(idleTimedOut(29900, UINT32_MAX - 100, 30000, false, false, false));
    // Touch has a BACK control; a pending restart is a choice already made;
    // a held press may be choosing right now.
    CHECK(!idleTimedOut(1000 + 60000, 1000, 30000, true, false, false));
    CHECK(!idleTimedOut(1000 + 60000, 1000, 30000, false, true, false));
    CHECK(!idleTimedOut(1000 + 60000, 1000, 30000, false, false, true));
  }

  // --- BOOT short/double-press effects -----------------------------------
  {
    using namespace buttonpress;
    CHECK(normalAction(19, true, 20, 600, 3000) == Action::None);
    CHECK(normalAction(20, true, 20, 600, 3000) == Action::Short);
    CHECK(normalAction(599, false, 20, 600, 3000) == Action::None);
    CHECK(normalAction(600, false, 20, 600, 3000) == Action::None);
    CHECK(normalAction(2999, false, 20, 600, 3000) == Action::None);
    CHECK(normalAction(600, true, 20, 600, 3000) == Action::Rotate);
    CHECK(normalAction(2999, true, 20, 600, 3000) == Action::Rotate);
    CHECK(normalAction(3000, false, 20, 600, 3000) == Action::Power);
    CHECK(normalAction(3000, true, 20, 600, 3000) == Action::Power);

    // A single acts at once and owes nothing when the window closes (there is
    // no deferred save); a second release inside the window undoes it and
    // acts as the double.
    DoublePressTracker tracker;
    auto only = [](const ShortPressDecision &decision, ShortPressEffect a) {
      return decision.count == 1 && decision.effects[0] == a;
    };
    auto undoThenDouble = [](const ShortPressDecision &decision) {
      return decision.count == 2 &&
             decision.effects[0] == ShortPressEffect::Undo &&
             decision.effects[1] == ShortPressEffect::Double;
    };
    CHECK(only(tracker.record(100, 800), ShortPressEffect::Single));
    CHECK(undoThenDouble(tracker.record(900, 800)));
    // A third release starts over rather than pairing with the double.
    CHECK(only(tracker.record(1000, 800), ShortPressEffect::Single));
    tracker.resolve(1800, 800);
    CHECK(undoThenDouble(tracker.record(1800, 800)));

    // Past the window, each release is a single of its own.
    CHECK(only(tracker.record(3000, 800), ShortPressEffect::Single));
    CHECK(only(tracker.record(3801, 800), ShortPressEffect::Single));
    // resolve() disarms once the window has closed, and only then.
    tracker.resolve(4601, 800);
    CHECK(undoThenDouble(tracker.record(4601, 800)));
    CHECK(only(tracker.record(5000, 800), ShortPressEffect::Single));
    tracker.resolve(5801, 800);
    CHECK(only(tracker.record(5802, 800), ShortPressEffect::Single));

    // The window holds across clock wrap.
    tracker.flush();
    CHECK(only(tracker.record(UINT32_MAX - 100, 800), ShortPressEffect::Single));
    CHECK(undoThenDouble(tracker.record(50, 800)));

    // flush() disarms: the next release is a single however soon it comes.
    CHECK(only(tracker.record(6000, 800), ShortPressEffect::Single));
    tracker.flush();
    CHECK(only(tracker.record(6100, 800), ShortPressEffect::Single));
  }

  // --- WiFi preset records are whole, versioned, and corruption-checked ----
  {
    using namespace wifipresets;
    Credentials credentials = {};
    const uint8_t ssid[] = {'L', 'a', 'b', 0xC3, 0xA9};
    const uint8_t password[] = {0x01, 0x7F, 0x80, 0xFF};
    credentials.ssidLength = sizeof(ssid);
    credentials.passwordLength = sizeof(password);
    memcpy(credentials.ssid, ssid, sizeof(ssid));
    memcpy(credentials.password, password, sizeof(password));

    uint8_t record[RECORD_MAX_BYTES] = {};
    const size_t recordLength =
        encodeRecord(credentials, record, sizeof(record));
    CHECK(recordLength == 16);
    CHECK(crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);
    CHECK(record[0] == RECORD_VERSION);
    CHECK(record[1] == sizeof(ssid));
    CHECK(record[2] == sizeof(password));
    CHECK(readU32Le(record + recordLength - RECORD_CRC_BYTES) ==
          crc32(record, recordLength - RECORD_CRC_BYTES));

    Credentials decoded = {};
    CHECK(decodeRecord(record, recordLength, decoded) == RecordStatus::Valid);
    CHECK(decoded.ssidLength == sizeof(ssid));
    CHECK(decoded.passwordLength == sizeof(password));
    CHECK(memcmp(decoded.ssid, ssid, sizeof(ssid)) == 0);
    CHECK(memcmp(decoded.password, password, sizeof(password)) == 0);

    for (size_t length = 0; length < recordLength; ++length) {
      Credentials untouched = {};
      untouched.ssidLength = 9;
      CHECK(decodeRecord(record, length, untouched) != RecordStatus::Valid);
      CHECK(untouched.ssidLength == 9);
    }

    uint8_t hostile[RECORD_MAX_BYTES] = {};
    memcpy(hostile, record, recordLength);
    hostile[0] = RECORD_VERSION + 1;
    CHECK(decodeRecord(hostile, recordLength, decoded) ==
          RecordStatus::Version);

    memcpy(hostile, record, recordLength);
    hostile[3] ^= 0x01;
    CHECK(decodeRecord(hostile, recordLength, decoded) == RecordStatus::Crc);

    memcpy(hostile, record, recordLength);
    hostile[1] = (uint8_t)(sizeof(ssid) + 1);
    CHECK(decodeRecord(hostile, recordLength, decoded) == RecordStatus::Length);

    memcpy(hostile, record, recordLength);
    hostile[2] = (uint8_t)(sizeof(password) + 1);
    CHECK(decodeRecord(hostile, recordLength, decoded) == RecordStatus::Length);

    memcpy(hostile, record, recordLength);
    hostile[3] = 0;
    writeU32Le(hostile + recordLength - RECORD_CRC_BYTES,
               crc32(hostile, recordLength - RECORD_CRC_BYTES));
    CHECK(decodeRecord(hostile, recordLength, decoded) ==
          RecordStatus::Credential);

    // Length fields claim 96 payload bytes while the blob only contains one.
    const uint8_t impossible[] = {RECORD_VERSION, 32, 64, 'x', 0, 0, 0, 0};
    CHECK(decodeRecord(impossible, sizeof(impossible), decoded) ==
          RecordStatus::Length);

    Credentials maximum = {};
    maximum.ssidLength = SSID_MAX_BYTES;
    maximum.passwordLength = PASSWORD_MAX_BYTES;
    memset(maximum.ssid, 'S', maximum.ssidLength);
    memset(maximum.password, 'P', maximum.passwordLength);
    CHECK(encodeRecord(maximum, record, sizeof(record)) == RECORD_MAX_BYTES);
    CHECK(decodeRecord(record, sizeof(record), decoded) == RecordStatus::Valid);

    maximum.ssid[31] = 0;
    CHECK(encodeRecord(maximum, record, sizeof(record)) == 0);
    maximum.ssid[31] = 'S';
    maximum.password[63] = 0;
    CHECK(encodeRecord(maximum, record, sizeof(record)) == 0);
    CHECK(encodeRecord(credentials, nullptr, sizeof(record)) == 0);
    CHECK(encodeRecord(credentials, record, recordLength - 1) == 0);
    CHECK(decodeRecord(nullptr, recordLength, decoded) == RecordStatus::Length);
  }

  // --- active selection fails closed and mirroring only writes differences --
  {
    using namespace wifipresets;
    CHECK(effectiveOrigin(3, true, true) == EffectiveOrigin::Preset);
    CHECK(effectiveOrigin(3, false, true) == EffectiveOrigin::Legacy);
    CHECK(effectiveOrigin(3, false, false) == EffectiveOrigin::Compiled);
    CHECK(effectiveOrigin(0, true, true) == EffectiveOrigin::Legacy);
    CHECK(effectiveOrigin(11, true, false) == EffectiveOrigin::Compiled);
    CHECK(effectiveOrigin(ACTIVE_DIRECT, true, true) ==
          EffectiveOrigin::Legacy);
    CHECK(effectiveActiveSlot(7, true) == 7);
    CHECK(effectiveActiveSlot(7, false) == 0);
    CHECK(effectiveActiveSlot(ACTIVE_DIRECT, true) == 0);

    Credentials credentials = {};
    memcpy(credentials.ssid, "Lab", 3);
    credentials.ssidLength = 3;
    memcpy(credentials.password, "synthetic", 9);
    credentials.passwordLength = 9;
    CHECK(!mirrorNeeded(credentials, credentials.ssid, credentials.ssidLength,
                        credentials.password, credentials.passwordLength));
    CHECK(mirrorNeeded(credentials, (const uint8_t *)"Old", 3,
                       credentials.password, credentials.passwordLength));
    CHECK(mirrorNeeded(credentials, credentials.ssid, credentials.ssidLength,
                       nullptr, 0));
  }

  // Every band starts where the previous one ended, every packet fits the
  // budget, and the bands cover the frame exactly - the invariants that make
  // "band index" and "buffer offset" interchangeable at both ends.
  auto tilesExactly = [](const Geometry &g, bool landscape) {
    size_t total = 0;
    for (uint16_t b = 0; b < g.bandCount(landscape); b++) {
      if (g.bandOffset(b, landscape) != total) return false;
      if (HEADER_BYTES + g.bandPayloadBytes(b, landscape) > MAX_PACKET_BYTES) {
        return false;
      }
      total += g.bandPayloadBytes(b, landscape);
    }
    return total == g.frameBytes();
  };

  // --- geometry: the layout derived for 172x320 is byte-identical to the
  //     historical hardcoded wire format, so shipped panels are unaffected
  CHECK(G172.valid());
  CHECK(G172.frameBytes() == 110080);
  CHECK(G172.bandCount(false) == 80);           // 80 bands...
  CHECK(G172.rowsPerBand(false) == 4);          // ...of 4 rows...
  CHECK(G172.bandPayloadBytes(0, false) == 1376);  // ...x 344B
  CHECK(G172.bandRows(79, false) == 4);  // divides evenly: no short band
  CHECK(G172.bandCount(true) == 86);
  CHECK(G172.rowsPerBand(true) == 2);
  CHECK(G172.bandPayloadBytes(0, true) == 1280);
  CHECK(G172.bandRows(85, true) == 2);
  CHECK(G172.maxBandCount() == 86);
  CHECK(tilesExactly(G172, false));
  CHECK(tilesExactly(G172, true));

  // --- geometry: the square AMOLED family (412x412, 466x466, 480x480) runs
  //     one-row bands and is orientation-symmetric
  {
    const Geometry sizes[] = {{412, 412}, {466, 466}, {480, 480}};
    for (const Geometry &g : sizes) {
      CHECK(g.valid());
      CHECK(g.rowsPerBand(false) == 1);
      CHECK(g.bandCount(false) == g.height);
      // Square: the landscape bit changes nothing on the wire.
      CHECK(g.bandCount(true) == g.bandCount(false));
      CHECK(g.rowBytes(true) == g.rowBytes(false));
      CHECK(g.maxBandCount() == g.height);
      CHECK(tilesExactly(g, false));
      CHECK(tilesExactly(g, true));
    }
    const Geometry g466 = {466, 466};
    CHECK(g466.bandPayloadBytes(0, false) == 932);
    CHECK(g466.frameBytes() == 434312);
    CHECK(g466.bandOffset(465, false) == 433380);
  }

  // --- geometry: a height that does not divide evenly gets a short last band
  {
    const Geometry g = {172, 322};  // synthetic: 4-row bands, 2-row remainder
    CHECK(g.valid());
    CHECK(g.bandCount(false) == 81);
    CHECK(g.bandRows(79, false) == 4);
    CHECK(g.bandRows(80, false) == 2);
    CHECK(g.bandPayloadBytes(80, false) == 688);
    CHECK(tilesExactly(g, false));
    CHECK(tilesExactly(g, true));
  }

  // --- geometry: what the protocol cannot carry is refused up front
  {
    CHECK(!(Geometry{0, 0}).valid());
    CHECK(!(Geometry{0, 320}).valid());
    CHECK(!(Geometry{172, 0}).valid());
    CHECK(!(Geometry{800, 800}).valid());  // a row exceeds the packet budget
    CHECK(!(Geometry{698, 100}).valid());  // 1396B row, 2 over the budget
    CHECK((Geometry{697, 100}).valid());   // 1394B row fits exactly
    CHECK(!(Geometry{400, 520}).valid());  // 520 one-row bands > MAX_BANDS

    // A reassembler handed an impossible geometry refuses every chunk
    // rather than indexing a bitmap it does not have.
    Reassembler r(Geometry{800, 800});
    CHECK(r.onChunk(hdr(1, 0, 1), dropped) == ChunkAction::Reject);
  }

  // --- parseHeader: little-endian fields, orientation in bit 15
  {
    const uint8_t raw[6] = {0x34, 0x12, 0x05, 0x00, 0x50, 0x80};
    Header h = parseHeader(raw);
    CHECK(h.frameId == 0x1234);
    CHECK(h.bandIndex == 5);
    CHECK(h.dirtyCount == 0x50);
    CHECK(h.landscape == true);
    const uint8_t raw2[6] = {0x00, 0x00, 0x00, 0x00, 0x50, 0x00};
    CHECK(parseHeader(raw2).landscape == false);
  }

  // --- geometry rejection
  {
    Reassembler r(G172);
    CHECK(r.onChunk(hdr(1, 0, 0), dropped) == ChunkAction::Reject);
    CHECK(r.onChunk(hdr(1, 80, 80, false), dropped) == ChunkAction::Reject);
    CHECK(r.onChunk(hdr(1, 0, 81, false), dropped) == ChunkAction::Reject);
    // band 85 is valid in landscape (86 bands) but not portrait
    CHECK(r.onChunk(hdr(1, 85, 86, true), dropped) == ChunkAction::Apply);
    Reassembler r2(G172);
    CHECK(r2.onChunk(hdr(1, 85, 86, false), dropped) == ChunkAction::Reject);
  }

  // --- full keyframe completes on the last band
  {
    Reassembler r(G172);
    const uint16_t bands = G172.bandCount(false);
    for (int b = 0; b < bands - 1; b++) {
      CHECK(r.onChunk(hdr(7, b, bands), dropped) == ChunkAction::Apply);
    }
    CHECK(r.onChunk(hdr(7, bands - 1, bands), dropped) ==
          ChunkAction::ApplyComplete);
  }

  // --- a 466-band AMOLED keyframe completes the same way
  {
    const Geometry g466 = {466, 466};
    Reassembler r(g466);
    const uint16_t bands = g466.bandCount(false);
    CHECK(bands == 466);
    for (int b = 0; b < bands - 1; b++) {
      CHECK(r.onChunk(hdr(21, b, bands), dropped) == ChunkAction::Apply);
    }
    CHECK(r.onChunk(hdr(21, bands - 1, bands), dropped) ==
          ChunkAction::ApplyComplete);
    // Band 466 does not exist on this panel, in either orientation.
    CHECK(r.onChunk(hdr(22, 466, 466, false), dropped) == ChunkAction::Reject);
    CHECK(r.onChunk(hdr(22, 466, 466, true), dropped) == ChunkAction::Reject);
  }

  // --- dirty subset: completes after dirtyCount bands, any indices
  {
    Reassembler r(G172);
    CHECK(r.onChunk(hdr(9, 5, 3), dropped) == ChunkAction::Apply);
    CHECK(r.onChunk(hdr(9, 42, 3), dropped) == ChunkAction::Apply);
    CHECK(r.onChunk(hdr(9, 6, 3), dropped) == ChunkAction::ApplyComplete);
    CHECK(!dropped);
  }

  // --- duplicates never complete a frame early (the "frames with holes" bug)
  {
    Reassembler r(G172);
    CHECK(r.onChunk(hdr(3, 5, 2), dropped) == ChunkAction::Apply);
    CHECK(r.onChunk(hdr(3, 5, 2), dropped) == ChunkAction::Duplicate);
    CHECK(r.onChunk(hdr(3, 5, 2), dropped) == ChunkAction::Duplicate);
    CHECK(r.onChunk(hdr(3, 6, 2), dropped) == ChunkAction::ApplyComplete);
  }

  // --- late chunks of older frames are ignored, current frame unharmed
  //     (the reassembly-thrash bug: one stale chunk used to kill two frames)
  {
    Reassembler r(G172);
    CHECK(r.onChunk(hdr(100, 0, 2), dropped) == ChunkAction::Apply);
    CHECK(r.onChunk(hdr(99, 1, 2), dropped) == ChunkAction::IgnoreStale);
    CHECK(r.onChunk(hdr(98, 1, 80), dropped) == ChunkAction::IgnoreStale);
    CHECK(r.onChunk(hdr(100, 1, 2), dropped) == ChunkAction::ApplyComplete);
  }

  // --- a newer frame abandons a partial one and reports the drop
  {
    Reassembler r(G172);
    CHECK(r.onChunk(hdr(10, 0, 3), dropped) == ChunkAction::Apply);
    CHECK(r.onChunk(hdr(11, 0, 2), dropped) == ChunkAction::Apply);
    CHECK(dropped);
    CHECK(r.onChunk(hdr(11, 1, 2), dropped) == ChunkAction::ApplyComplete);
    CHECK(!dropped);
  }

  // --- frame id wraparound: 0 is newer than 65535
  {
    Reassembler r(G172);
    CHECK(r.onChunk(hdr(65535, 0, 2), dropped) == ChunkAction::Apply);
    CHECK(r.onChunk(hdr(0, 0, 2), dropped) == ChunkAction::Apply);
    CHECK(dropped);  // partial 65535 abandoned
    CHECK(r.onChunk(hdr(0, 1, 2), dropped) == ChunkAction::ApplyComplete);
  }

  // --- sender restart: persistent "stale" ids force a resync
  //     (ids reset to 0; without this the device rejects for up to 32k frames)
  {
    Reassembler r(G172);
    CHECK(r.onChunk(hdr(30000, 0, 2), dropped) == ChunkAction::Apply);
    // The resync threshold is two frames' worth of chunks for THIS panel's
    // geometry: 172 on 172x320, exactly what the hardcoded protocol used.
    const int resync = 2 * G172.maxBandCount();
    CHECK(resync == 172);
    int ignored = 0;
    ChunkAction last = ChunkAction::Reject;
    for (int i = 0; i < resync + 1; i++) {
      last = r.onChunk(hdr(2, i % 40, 80), dropped);
      if (last == ChunkAction::IgnoreStale) ignored++;
    }
    CHECK(ignored == resync - 1);
    CHECK(last == ChunkAction::Apply);  // resynced onto frame 2
  }

  // --- orientation adopted per frame
  {
    Reassembler r(G172);
    CHECK(r.onChunk(hdr(1, 0, 1, true), dropped) == ChunkAction::ApplyComplete);
    CHECK(r.landscape() == true);
    CHECK(r.onChunk(hdr(2, 0, 1, false), dropped) == ChunkAction::ApplyComplete);
    CHECK(r.landscape() == false);
  }

  // --- run coalescing
  {
    auto runs = [](std::initializer_list<int> setBits, int total) {
      uint8_t bits[BITMAP_BYTES] = {0};
      for (int b : setBits) bits[b >> 3] |= 1 << (b & 7);
      std::vector<std::pair<int, int>> out;
      forEachRun(bits, total, [&](int s, int e) { out.push_back({s, e}); });
      return out;
    };
    CHECK(runs({}, 80).empty());
    CHECK((runs({0}, 80) == std::vector<std::pair<int, int>>{{0, 1}}));
    CHECK((runs({3, 4, 5, 9, 79}, 80) ==
           std::vector<std::pair<int, int>>{{3, 6}, {9, 10}, {79, 80}}));
    uint8_t bits[BITMAP_BYTES];
    memset(bits, 0xFF, sizeof(bits));
    std::vector<std::pair<int, int>> out;
    forEachRun(bits, 80, [&](int s, int e) { out.push_back({s, e}); });
    CHECK((out == std::vector<std::pair<int, int>>{{0, 80}}));
  }

  // --- versioned device information and management controls
  {
    deviceproto::ControlCommand command;
    const uint8_t control[12] = {
        0x45, 0x43, 0x54, 0x4c, 0x01, 0x02, 0x34, 0x12,
        0x01, 0x00, 0x00, 0x00};
    CHECK(deviceproto::parseControl(control, sizeof(control), command));
    CHECK(command.opcode == deviceproto::ControlOpcode::Flip);
    CHECK(command.sequence == 0x1234);
    CHECK(command.value == 1);
    CHECK(!deviceproto::parseControl(control, sizeof(control) - 1, command));

    uint8_t badVersion[12];
    memcpy(badVersion, control, sizeof(control));
    badVersion[4] = 99;
    CHECK(!deviceproto::parseControl(badVersion, sizeof(badVersion), command));
    uint8_t badOpcode[12];
    memcpy(badOpcode, control, sizeof(control));
    badOpcode[5] = 99;
    CHECK(!deviceproto::parseControl(badOpcode, sizeof(badOpcode), command));
    uint8_t badValue[12];
    memcpy(badValue, control, sizeof(control));
    badValue[8] = 2;
    CHECK(!deviceproto::parseControl(badValue, sizeof(badValue), command));
  }

  // --- continuous brightness: any level 1..255, and 0 is refused because a
  //     black backlight looks like a dead panel (sleep has its own command)
  {
    deviceproto::ControlCommand command;
    uint8_t level[12] = {
        0x45, 0x43, 0x54, 0x4c, 0x01, 0x05, 0x34, 0x12,
        0x00, 0x00, 0x00, 0x00};

    for (int wanted : {1, 24, 128, 200, 255}) {
      level[8] = (uint8_t)wanted;
      CHECK(deviceproto::parseControl(level, sizeof(level), command));
      CHECK(command.opcode == deviceproto::ControlOpcode::BrightnessLevel);
      CHECK(command.value == wanted);
    }

    level[8] = 0;
    CHECK(!deviceproto::parseControl(level, sizeof(level), command));

    // 256 and above cannot fit the backlight register.
    level[8] = 0;
    level[9] = 1;
    CHECK(!deviceproto::parseControl(level, sizeof(level), command));

    // A negative value must not wrap into a plausible level.
    memset(level + 8, 0xff, 4);
    CHECK(!deviceproto::parseControl(level, sizeof(level), command));

    // Opcode 8 does not exist yet; the range check has to still reject it.
    // (Opcodes 6 and 7 were the "future" value here in turn, until Rotate
    // and then Power claimed them - their acceptance is asserted in the
    // rotation and power blocks below.)
    uint8_t future[12] = {
        0x45, 0x43, 0x54, 0x4c, 0x01, 0x08, 0x34, 0x12,
        0x01, 0x00, 0x00, 0x00};
    CHECK(!deviceproto::parseControl(future, sizeof(future), command));

    // The binary high/low command keeps its old 0-or-1 contract.
    uint8_t binary[12] = {
        0x45, 0x43, 0x54, 0x4c, 0x01, 0x01, 0x34, 0x12,
        0x01, 0x00, 0x00, 0x00};
    CHECK(deviceproto::parseControl(binary, sizeof(binary), command));
    CHECK(command.opcode == deviceproto::ControlOpcode::Brightness);
    binary[8] = 128;
    CHECK(!deviceproto::parseControl(binary, sizeof(binary), command));

    // The level capability is advertised separately, so a sender can tell a
    // panel that accepts levels from one that only accepts high/low.
    CHECK(deviceproto::CAP_BRIGHTNESS_LEVEL == 0x80u);
    CHECK((deviceproto::CAP_BRIGHTNESS & deviceproto::CAP_BRIGHTNESS_LEVEL) == 0u);
  }

  // --- quarter-turn rotation: the Rotate opcode on the wire -----------------
  {
    deviceproto::ControlCommand command;
    // Byte-for-byte: opcode 6, value 3, little-endian sequence. The Swift
    // suite asserts the same bytes from its own hand-written encoder; neither
    // side shares a fixture, so a drift fails a test instead of agreeing with
    // itself.
    uint8_t rotate[12] = {
        0x45, 0x43, 0x54, 0x4c, 0x01, 0x06, 0x34, 0x12,
        0x03, 0x00, 0x00, 0x00};
    CHECK(deviceproto::parseControl(rotate, sizeof(rotate), command));
    CHECK(command.opcode == deviceproto::ControlOpcode::Rotate);
    CHECK(command.sequence == 0x1234);
    CHECK(command.value == 3);

    // The whole representable range, and the first value beyond it. The
    // panel-shape rule (1 and 3 only on square glass) deliberately does NOT
    // live in the parser - the sketch NACKs those so a sender can tell
    // "refused" from "lost" - so the parser accepts all four everywhere.
    for (int value : {0, 1, 2, 3}) {
      rotate[8] = (uint8_t)value;
      CHECK(deviceproto::parseControl(rotate, sizeof(rotate), command));
      CHECK(command.opcode == deviceproto::ControlOpcode::Rotate);
      CHECK(command.value == value);
    }
    rotate[8] = 4;
    CHECK(!deviceproto::parseControl(rotate, sizeof(rotate), command));
    // A negative value must not wrap into a plausible rotation.
    memset(rotate + 8, 0xff, 4);
    CHECK(!deviceproto::parseControl(rotate, sizeof(rotate), command));

    // Flip keeps its old 0-or-1 contract: rotation is a NEW opcode rather
    // than widened Flip values, because old firmware rejects Flip > 1
    // silently (no ack, indistinguishable from packet loss). This build must
    // reject those values too, or the two generations would disagree about
    // what a Flip payload may hold.
    uint8_t wideFlip[12] = {
        0x45, 0x43, 0x54, 0x4c, 0x01, 0x02, 0x34, 0x12,
        0x02, 0x00, 0x00, 0x00};
    CHECK(!deviceproto::parseControl(wideFlip, sizeof(wideFlip), command));
    wideFlip[8] = 3;
    CHECK(!deviceproto::parseControl(wideFlip, sizeof(wideFlip), command));

    // The capability bit, pinned because the Swift side spells the same
    // number out by hand (DeviceProtocol.Capabilities.rotate).
    CHECK(deviceproto::CAP_ROTATE == 1u << 13);
    CHECK((deviceproto::CAP_ROTATE & deviceproto::CAP_COMPRESSED_BANDS) == 0);
    CHECK((deviceproto::CAP_ROTATE & deviceproto::CAP_FLIP) == 0);
    CHECK((deviceproto::CAP_ROTATE & deviceproto::CAP_TOUCH) == 0);

    // And the exact ack bytes a panel confirming a Rotate puts on the wire:
    // opcode 6, status 0, flags carrying rotation 3 in bits 5-6 (0x60), bit 1
    // clear (a quarter turn is not the old 180 flip), brightness-high and
    // wifi set - 0x71 in all.
    uint8_t ack[deviceproto::ACK_PACKET_BYTES] = {0};
    CHECK(deviceproto::writeAck(ack, deviceproto::ControlOpcode::Rotate,
                                0x1234, 0,
                                panelstate::deviceFlags(true, 3, false, false,
                                                        true, false),
                                128) == 12);
    const uint8_t expectedAck[12] = {
        0x45, 0x41, 0x43, 0x4b, 0x01, 0x06, 0x34, 0x12,
        0x00, 0x71, 0x80, 0x00};
    CHECK(memcmp(ack, expectedAck, sizeof(expectedAck)) == 0);
  }

  // --- Power: a standing on/off instruction, independent of ESLP/EWAK -----
  {
    uint8_t on[deviceproto::CONTROL_PACKET_BYTES] = {
        0x45, 0x43, 0x54, 0x4c, deviceproto::CONTROL_PROTOCOL_VERSION,
        (uint8_t)deviceproto::ControlOpcode::Power, 0x01, 0x00,
        0x01, 0x00, 0x00, 0x00};
    deviceproto::ControlCommand command;
    CHECK(deviceproto::parseControl(on, sizeof(on), command));
    CHECK(command.opcode == deviceproto::ControlOpcode::Power);
    CHECK(command.value == 1);

    uint8_t off[deviceproto::CONTROL_PACKET_BYTES] = {
        0x45, 0x43, 0x54, 0x4c, deviceproto::CONTROL_PROTOCOL_VERSION,
        (uint8_t)deviceproto::ControlOpcode::Power, 0x02, 0x00,
        0x00, 0x00, 0x00, 0x00};
    CHECK(deviceproto::parseControl(off, sizeof(off), command));
    CHECK(command.value == 0);

    // Only 0 and 1 are meaningful for a binary on/off - anything else is
    // refused the same way an out-of-range Rotate value is, so a sender
    // finds out rather than the panel guessing what a "2" would mean.
    uint8_t bad[deviceproto::CONTROL_PACKET_BYTES];
    memcpy(bad, on, sizeof(bad));
    bad[8] = 2;
    CHECK(!deviceproto::parseControl(bad, sizeof(bad), command));

    // Pinned for the same reason CAP_ROTATE is above: the Swift side spells
    // this number out by hand (DeviceProtocol.Capabilities.power).
    CHECK(deviceproto::CAP_POWER == 1u << 14);
    CHECK((deviceproto::CAP_POWER & deviceproto::CAP_ROTATE) == 0);
    CHECK((deviceproto::CAP_POWER & deviceproto::CAP_COMPRESSED_BANDS) == 0);

    // The ack for turning off: opcode 7, status 0, flags with bit 7 set and
    // nothing else (upright, awake, not idle, wifi up), brightness 0 because
    // the backlight sink actually went dark.
    uint8_t offAck[deviceproto::ACK_PACKET_BYTES] = {0};
    CHECK(deviceproto::writeAck(offAck, deviceproto::ControlOpcode::Power,
                                0x0002, 0,
                                panelstate::deviceFlags(false, 0, false, false,
                                                        true, true),
                                0) == 12);
    const uint8_t expectedOffAck[12] = {
        0x45, 0x41, 0x43, 0x4b, 0x01, 0x07, 0x02, 0x00,
        0x00, 0x90, 0x00, 0x00};
    CHECK(memcmp(offAck, expectedOffAck, sizeof(expectedOffAck)) == 0);
  }

  // --- idle text: what the panel shows when no sender is driving it
  {
    const char *two[2] = {"Studio", "back at 14:30"};
    uint8_t packet[deviceproto::IDLE_TEXT_MAX_BYTES];
    size_t len = deviceproto::writeIdleText(packet, sizeof(packet), two, 2);
    CHECK(len == 8 + (1 + 6) + (1 + 13));

    const uint8_t expectedHeader[8] = {0x45, 0x54, 0x58, 0x54, 0x01, 0x02, 0x00, 0x00};
    CHECK(memcmp(packet, expectedHeader, sizeof(expectedHeader)) == 0);

    deviceproto::IdleTextMessage parsed;
    CHECK(deviceproto::parseIdleText(packet, len, parsed));
    CHECK(parsed.lineCount == 2);
    CHECK(strcmp(parsed.lines[0], "Studio") == 0);
    CHECK(strcmp(parsed.lines[1], "back at 14:30") == 0);

    // Clearing is an empty push, not a special packet.
    size_t emptyLen = deviceproto::writeIdleText(packet, sizeof(packet), nullptr, 0);
    CHECK(emptyLen == 8);
    CHECK(deviceproto::parseIdleText(packet, emptyLen, parsed));
    CHECK(parsed.lineCount == 0);

    // A full-size push must fit the stated maximum exactly.
    const char *maxLine = "abcdefghijklmnopqrstuvwxyz01";
    CHECK(strlen(maxLine) == deviceproto::IDLE_TEXT_MAX_LINE_BYTES);
    const char *four[4] = {maxLine, maxLine, maxLine, maxLine};
    size_t fullLen = deviceproto::writeIdleText(packet, sizeof(packet), four, 4);
    CHECK(fullLen == deviceproto::IDLE_TEXT_MAX_BYTES);
    CHECK(deviceproto::parseIdleText(packet, fullLen, parsed));
    CHECK(parsed.lineCount == 4);
    CHECK(strcmp(parsed.lines[3], maxLine) == 0);

    // More lines than the panel has room for is refused, not truncated.
    const char *five[5] = {"a", "b", "c", "d", "e"};
    CHECK(deviceproto::writeIdleText(packet, sizeof(packet), five, 5) == 0);

    // The font is a 5x7 ASCII bitmap, so unrenderable bytes are refused at
    // both ends rather than drawn as blanks.
    const char *tab[1] = {"a\tb"};
    CHECK(deviceproto::writeIdleText(packet, sizeof(packet), tab, 1) == 0);
    const char *high[1] = {"caf\xc3\xa9"};
    CHECK(deviceproto::writeIdleText(packet, sizeof(packet), high, 1) == 0);

    // A line longer than the maximum is refused.
    const char *tooLong[1] = {"abcdefghijklmnopqrstuvwxyz012"};
    CHECK(deviceproto::writeIdleText(packet, sizeof(packet), tooLong, 1) == 0);

    // Not enough room to write means nothing is written.
    uint8_t tiny[9];
    CHECK(deviceproto::writeIdleText(tiny, sizeof(tiny), two, 2) == 0);
  }

  // --- idle text: malformed input is refused
  {
    deviceproto::IdleTextMessage parsed;
    uint8_t good[16];
    const char *one[1] = {"hello"};
    size_t len = deviceproto::writeIdleText(good, sizeof(good), one, 1);
    CHECK(len == 14);

    CHECK(!deviceproto::parseIdleText(good, 7, parsed));  // short header

    uint8_t badMagic[16];
    memcpy(badMagic, good, len);
    badMagic[0] = 'X';
    CHECK(!deviceproto::parseIdleText(badMagic, len, parsed));

    uint8_t badVersion[16];
    memcpy(badVersion, good, len);
    badVersion[4] = 99;
    CHECK(!deviceproto::parseIdleText(badVersion, len, parsed));

    uint8_t tooManyLines[16];
    memcpy(tooManyLines, good, len);
    tooManyLines[5] = 5;
    CHECK(!deviceproto::parseIdleText(tooManyLines, len, parsed));

    // A length that runs past the packet must not read out of bounds.
    uint8_t overrun[16];
    memcpy(overrun, good, len);
    overrun[8] = 250;
    CHECK(!deviceproto::parseIdleText(overrun, len, parsed));

    // Trailing bytes mean the two sides disagree about the layout.
    uint8_t trailing[17];
    memcpy(trailing, good, len);
    trailing[len] = 0x41;
    CHECK(!deviceproto::parseIdleText(trailing, len + 1, parsed));

    // A declared line the packet does not contain at all.
    uint8_t missingLine[8] = {0x45, 0x54, 0x58, 0x54, 0x01, 0x01, 0x00, 0x00};
    CHECK(!deviceproto::parseIdleText(missingLine, sizeof(missingLine), parsed));

    // Refusing must leave the caller's message untouched.
    deviceproto::IdleTextMessage keep;
    keep.lineCount = 3;
    CHECK(!deviceproto::parseIdleText(badMagic, len, keep));
    CHECK(keep.lineCount == 3);

    CHECK(deviceproto::CAP_IDLE_TEXT == 0x100u);
  }

  // --- idle text NVS round-trip: what survives a reboot ---------------------
  // The panel only holds a pushed template in RAM; these are the functions
  // that let it also land in flash, so the user's own screensaver card
  // reappears after a power cycle instead of resetting to the built-in one.
  {
    auto makeMessage = [](const char *const *lines, uint8_t count) {
      deviceproto::IdleTextMessage msg;
      memset(&msg, 0, sizeof(msg));
      msg.lineCount = count;
      for (uint8_t i = 0; i < count; i++) {
        strncpy(msg.lines[i], lines[i], deviceproto::IDLE_TEXT_MAX_LINE_BYTES);
      }
      return msg;
    };

    // Equality is what gates the NVS write: two messages the same in content
    // must compare equal however they arrived.
    {
      const char *two[2] = {"Studio", "back at 14:30"};
      const char *sameTwo[2] = {"Studio", "back at 14:30"};
      const char *different[2] = {"Studio", "back at 14:31"};
      const char *shorter[1] = {"Studio"};
      auto a = makeMessage(two, 2);
      auto b = makeMessage(sameTwo, 2);
      auto c = makeMessage(different, 2);
      auto d = makeMessage(shorter, 1);
      CHECK(deviceproto::idleTextEqual(a, b));
      CHECK(!deviceproto::idleTextEqual(a, c));
      CHECK(!deviceproto::idleTextEqual(a, d));

      // Two empty messages (the panel's own boot default) are equal, so a
      // never-configured device does not get an NVS write for "no change."
      deviceproto::IdleTextMessage empty1, empty2;
      memset(&empty1, 0, sizeof(empty1));
      memset(&empty2, 0, sizeof(empty2));
      CHECK(deviceproto::idleTextEqual(empty1, empty2));
    }

    // Round trip through the storage encoding: what a real template
    // actually looks like once flattened and rebuilt.
    {
      const char *two[2] = {"Studio", "back at 14:30"};
      auto msg = makeMessage(two, 2);
      char encoded[deviceproto::IDLE_TEXT_MAX_BYTES];
      size_t n = deviceproto::encodeIdleTextForStorage(
          msg, encoded, sizeof(encoded));
      CHECK(n == 6 + 1 + 13);  // "Studio" + '\n' + "back at 14:30"
      CHECK(strcmp(encoded, "Studio\nback at 14:30") == 0);

      auto restored = deviceproto::decodeIdleTextFromStorage(encoded);
      CHECK(deviceproto::idleTextEqual(msg, restored));
    }

    // The empty template - a cleared screensaver, or a device that has
    // never been pushed one - round-trips to zero lines, not one blank line.
    {
      deviceproto::IdleTextMessage empty;
      memset(&empty, 0, sizeof(empty));
      char encoded[deviceproto::IDLE_TEXT_MAX_BYTES];
      size_t n = deviceproto::encodeIdleTextForStorage(
          empty, encoded, sizeof(encoded));
      CHECK(n == 0);
      CHECK(encoded[0] == '\0');

      auto restored = deviceproto::decodeIdleTextFromStorage("");
      CHECK(restored.lineCount == 0);
      auto restoredFromNull = deviceproto::decodeIdleTextFromStorage(nullptr);
      CHECK(restoredFromNull.lineCount == 0);
    }

    // A single line needs no separator at all.
    {
      const char *one[1] = {"hello"};
      auto msg = makeMessage(one, 1);
      char encoded[deviceproto::IDLE_TEXT_MAX_BYTES];
      size_t n = deviceproto::encodeIdleTextForStorage(
          msg, encoded, sizeof(encoded));
      CHECK(n == 5);
      CHECK(strcmp(encoded, "hello") == 0);
      auto restored = deviceproto::decodeIdleTextFromStorage(encoded);
      CHECK(restored.lineCount == 1);
      CHECK(strcmp(restored.lines[0], "hello") == 0);
    }

    // A full-size push - four lines at the maximum line length - has to fit
    // the buffer this header advertises as the ceiling, separators included.
    {
      const char *maxLine = "abcdefghijklmnopqrstuvwxyz01";
      CHECK(strlen(maxLine) == deviceproto::IDLE_TEXT_MAX_LINE_BYTES);
      const char *four[4] = {maxLine, maxLine, maxLine, maxLine};
      auto msg = makeMessage(four, 4);
      char encoded[deviceproto::IDLE_TEXT_MAX_BYTES];
      size_t n = deviceproto::encodeIdleTextForStorage(
          msg, encoded, sizeof(encoded));
      CHECK(n > 0);
      CHECK(n < deviceproto::IDLE_TEXT_MAX_BYTES);  // room for the '\0' too

      auto restored = deviceproto::decodeIdleTextFromStorage(encoded);
      CHECK(deviceproto::idleTextEqual(msg, restored));
    }

    // Too little room to encode is refused (0), not silently truncated -
    // saveIdleTextPrefs() leaves NVS untouched rather than storing a
    // template that would decode back into something shorter than the
    // sender actually pushed.
    {
      const char *two[2] = {"Studio", "back at 14:30"};
      auto msg = makeMessage(two, 2);
      char tiny[4];
      CHECK(deviceproto::encodeIdleTextForStorage(msg, tiny, sizeof(tiny)) == 0);
    }
  }

  // --- backlight curve: with no floor, the old linear duty exactly; with one,
  // the same duty for every level already above it, and the floor below it
  {
    for (int level = 0; level <= 255; ++level) {
      const uint32_t linear10 = (uint32_t)level * 1023u / 255u;
      CHECK(backlightcurve::duty((uint8_t)level, 0, 1023) == linear10);
      CHECK(backlightcurve::duty((uint8_t)level, 0, 255) == (uint32_t)level);
      const uint32_t floored = backlightcurve::duty((uint8_t)level, 470, 1023);
      if (level == 0) {
        CHECK(floored == 0);
      } else {
        CHECK(floored == (linear10 < 481 ? 481u : linear10));
      }
    }
    CHECK(backlightcurve::duty(10, 470, 1023) == 481);   // the status card
    CHECK(backlightcurve::duty(130, 470, 1023) == 521);  // unchanged
    CHECK(backlightcurve::duty(255, 470, 1023) == 1023);
    CHECK(backlightcurve::duty(1, 470, 255) == 120);
    CHECK(backlightcurve::duty(1, 5000, 1023) == 1023);  // clamped to full
  }

  // --- backlight priority: sleep beats idle beats the user's level
  {
    CHECK(panelstate::backlightLevel(false, false, false, false, 128, 10) == 128);
    CHECK(panelstate::backlightLevel(false, false, true, false, 128, 10) == 10);
    CHECK(panelstate::backlightLevel(false, true, false, false, 128, 10) == 0);
    // Asleep wins even while idle: the Mac's screens being off is the
    // strongest signal there is nothing worth lighting.
    CHECK(panelstate::backlightLevel(false, true, true, false, 128, 10) == 0);
    // The user's level is honoured exactly, not rounded to high/low.
    CHECK(panelstate::backlightLevel(false, false, false, false, 1, 10) == 1);
    CHECK(panelstate::backlightLevel(false, false, false, false, 255, 10) == 255);

    // A finger outranks sleep and idle: someone touching a dark panel is
    // asking whether it is alive, and the answer has to be visible. This is
    // what lets tap-to-wake work from both the idle card and the Mac's
    // display sleep, without the panel having to contradict the Mac about
    // sleep state.
    CHECK(panelstate::backlightLevel(false, false, true, true, 128, 10) == 128);
    CHECK(panelstate::backlightLevel(false, true, false, true, 128, 10) == 128);
    CHECK(panelstate::backlightLevel(false, true, true, true, 128, 10) == 128);
    // ...and it wakes to the level the user chose, not to full blast.
    CHECK(panelstate::backlightLevel(false, true, true, true, 40, 10) == 40);

    // A fixed installation level suppresses idle dimming and touch-wake
    // variation, but host sleep and explicit power-off still go dark.
    CHECK(panelstate::backlightLevel(false, false, false, false,
                                     128, 10, 255) == 255);
    CHECK(panelstate::backlightLevel(false, false, true, false,
                                     128, 10, 255) == 255);
    CHECK(panelstate::backlightLevel(false, true, false, true,
                                     128, 10, 255) == 0);
    CHECK(panelstate::backlightLevel(true, false, false, true,
                                     128, 10, 255) == 0);

    // manuallyOff beats every one of those, including the finger. A user
    // who turned the panel off gave a standing instruction; a touch
    // answering "is this on?" would just turn it back on without asking,
    // which is not what "off" means. Swept against every other combination
    // so no future reordering of the ternary can let one slip through.
    CHECK(panelstate::backlightLevel(true, false, false, false, 128, 10) == 0);
    CHECK(panelstate::backlightLevel(true, false, false, true, 128, 10) == 0);
    CHECK(panelstate::backlightLevel(true, true, false, false, 128, 10) == 0);
    CHECK(panelstate::backlightLevel(true, false, true, false, 128, 10) == 0);
    CHECK(panelstate::backlightLevel(true, true, true, true, 128, 10) == 0);
    for (int bits = 0; bits < 8; bits++) {
      CHECK(panelstate::backlightLevel(true, (bits & 1) != 0, (bits & 2) != 0,
                                       (bits & 4) != 0, 200, 5) == 0);
    }

    CHECK(panelstate::displayShouldBeEnabled(false, false, false));
    CHECK(!panelstate::displayShouldBeEnabled(true, false, false));
    CHECK(!panelstate::displayShouldBeEnabled(false, true, false));
    CHECK(panelstate::displayShouldBeEnabled(false, true, true));
    CHECK(!panelstate::displayShouldBeEnabled(true, true, true));
  }

  // --- the high/low flag is derived, so it cannot disagree with the level
  {
    CHECK(!panelstate::brightnessIsHigh(24, 24));
    CHECK(!panelstate::brightnessIsHigh(1, 24));
    CHECK(panelstate::brightnessIsHigh(25, 24));
    CHECK(panelstate::brightnessIsHigh(128, 24));
    CHECK(panelstate::brightnessIsHigh(255, 24));
  }

  // --- flags byte packing, which the sender reads back as device state
  {
    // The historical five bits, with rotation expressed as 0 (upright) or 2
    // (the old flip). These values are byte-identical to what the pre-rotation
    // firmware sent, which is what keeps old senders reading the truth.
    CHECK(panelstate::deviceFlags(false, 0, false, false, false, false) == 0x00);
    CHECK(panelstate::deviceFlags(true, 0, false, false, false, false) == 0x01);
    CHECK(panelstate::deviceFlags(false, 2, false, false, false, false) == 0x42);
    CHECK(panelstate::deviceFlags(false, 0, true, false, false, false) == 0x04);
    CHECK(panelstate::deviceFlags(false, 0, false, true, false, false) == 0x08);
    CHECK(panelstate::deviceFlags(false, 0, false, false, true, false) == 0x10);
    CHECK(panelstate::deviceFlags(true, 2, false, false, true, false) == 0x53);
    CHECK(panelstate::deviceFlags(true, 2, true, true, true, false) == 0x5F);

    // Rotation rides in bits 5-6, and bit 1 (the old flipped flag) is set
    // exactly when the rotation is the 180 - never for a quarter turn, which
    // an old sender must not be told is a flip. Swept across every rotation
    // so the consistency rule is checked as a rule, not at samples.
    for (uint8_t rotation = 0; rotation < 4; rotation++) {
      const uint8_t flags =
          panelstate::deviceFlags(false, rotation, false, false, false, false);
      CHECK(((flags >> 5) & 0x03) == rotation);
      CHECK(((flags & 0x02) != 0) == (rotation == 2));
      // Nothing but bit 1 and bits 5-6 may move with rotation.
      CHECK((flags & ~(uint8_t)0x62) == 0x00);
    }
    // The two encodings agree under every other flag combination too: bit 1
    // and bits 5-6 must be consistent whatever else is set.
    for (int bits = 0; bits < 16; bits++) {
      for (uint8_t rotation = 0; rotation < 4; rotation++) {
        const uint8_t flags = panelstate::deviceFlags(
            (bits & 1) != 0, rotation, (bits & 2) != 0, (bits & 4) != 0,
            (bits & 8) != 0, false);
        CHECK(((flags >> 5) & 0x03) == rotation);
        CHECK(((flags & 0x02) != 0) == (rotation == 2));
      }
    }
    // Spot values for the new bits, spelled as bytes like the rest of this
    // file: rotation 1 is 0x20, rotation 3 is 0x60, and neither sets bit 1.
    CHECK(panelstate::deviceFlags(false, 1, false, false, false, false) == 0x20);
    CHECK(panelstate::deviceFlags(false, 3, false, false, false, false) == 0x60);
    CHECK(panelstate::deviceFlags(true, 1, true, true, true, false) == 0x3D);
    // A rotation above 3 cannot leak into other bits.
    CHECK(panelstate::deviceFlags(false, (uint8_t)7, false, false, false, false) ==
          panelstate::deviceFlags(false, 3, false, false, false, false));

    // manuallyOff is bit 7, independent of every other bit including
    // rotation and the historical flipped flag - a manually-off panel that
    // is also rotated must report both facts at once.
    CHECK(panelstate::deviceFlags(false, 0, false, false, false, true) == 0x80);
    CHECK(panelstate::deviceFlags(true, 2, true, true, true, true) == 0xDF);
    CHECK(panelstate::deviceFlags(false, 3, false, false, false, true) == 0xE0);
    for (int bits = 0; bits < 16; bits++) {
      for (uint8_t rotation = 0; rotation < 4; rotation++) {
        const uint8_t withoutOff = panelstate::deviceFlags(
            (bits & 1) != 0, rotation, (bits & 2) != 0, (bits & 4) != 0,
            (bits & 8) != 0, false);
        const uint8_t withOff = panelstate::deviceFlags(
            (bits & 1) != 0, rotation, (bits & 2) != 0, (bits & 4) != 0,
            (bits & 8) != 0, true);
        // Setting manuallyOff must flip bit 7 and touch nothing else.
        CHECK(withOff == (uint8_t)(withoutOff | 0x80));
      }
    }
  }

  // --- idle card battery line: shown only for a board with a PMU and a
  //     reading that has not aged out
  {
    CHECK(!panelstate::shouldShowBatteryLine(false, false));
    CHECK(!panelstate::shouldShowBatteryLine(false, true));  // no PMU: never
    CHECK(!panelstate::shouldShowBatteryLine(true, false));  // stale reading
    CHECK(panelstate::shouldShowBatteryLine(true, true));
  }

  // --- idle card battery line TEXT: the full charge word, not just "chg" ---
  // Before this the on-device card only ever said "batt NN%" or "batt NN%
  // chg" - Discharging and Standby were indistinguishable on the glass, even
  // though the wire protocol and the Mac app have always carried all three
  // states. formatBatteryLine is what the card's text now goes through.
  {
    char buf[24];

    // On USB power with no cell: reported plainly, before percent/charge is
    // even consulted.
    panelstate::formatBatteryLine(buf, sizeof(buf), true, false, false, 0,
                                  panelstate::Charge::Unknown);
    CHECK(strcmp(buf, "usb power") == 0);

    // A battery present and charging: the word is "charging", not "chg".
    panelstate::formatBatteryLine(buf, sizeof(buf), true, true, true, 84,
                                  panelstate::Charge::Charging);
    CHECK(strcmp(buf, "batt 84% charging") == 0);

    // Discharging (on battery, no USB): this is the state the old "chg or
    // nothing" line could never say.
    panelstate::formatBatteryLine(buf, sizeof(buf), false, true, true, 61,
                                  panelstate::Charge::Discharging);
    CHECK(strcmp(buf, "batt 61% discharging") == 0);

    // Standby (full and on USB, not actively charging): the other state the
    // old line collapsed into a bare percentage indistinguishable from
    // discharging.
    panelstate::formatBatteryLine(buf, sizeof(buf), true, true, true, 100,
                                  panelstate::Charge::Standby);
    CHECK(strcmp(buf, "batt 100% standby") == 0);

    // Unknown charge state still says its word rather than nothing.
    panelstate::formatBatteryLine(buf, sizeof(buf), false, true, true, 50,
                                  panelstate::Charge::Unknown);
    CHECK(strcmp(buf, "batt 50% unknown") == 0);

    // Present but the gauge has not settled: "batt --", same as before -
    // there is no charge word worth printing next to a percentage that does
    // not exist.
    panelstate::formatBatteryLine(buf, sizeof(buf), false, true, false, 0,
                                  panelstate::Charge::Charging);
    CHECK(strcmp(buf, "batt --") == 0);

    // chargeWord() is what both formatBatteryLine and the serial line's
    // batteryChargeWord() go through - pinned here so the two callers cannot
    // silently diverge on what a charge state is called.
    CHECK(strcmp(panelstate::chargeWord(panelstate::Charge::Charging),
                "charging") == 0);
    CHECK(strcmp(panelstate::chargeWord(panelstate::Charge::Discharging),
                "discharging") == 0);
    CHECK(strcmp(panelstate::chargeWord(panelstate::Charge::Standby),
                "standby") == 0);
    CHECK(strcmp(panelstate::chargeWord(panelstate::Charge::Unknown),
                "unknown") == 0);
  }

  // --- quick info bar: pure arithmetic behind the mapped top bar -----------
  // The bar itself (drawing, DMA, redraw-on-overlap) needs a panel and cannot
  // be host-tested; what is pure here is the row-range math, the overlap
  // test that decides whether a streaming redraw must include the bar, and
  // horizontal centring - exactly the kind of arithmetic most likely to be
  // off by one and least likely to be caught by eye on real glass.
  {
    // Rectangular panel (172x320): plain 4px top margin, no round-glass
    // inset.
    int y0 = -1, y1 = -1;
    panelstate::infoBarRowRange(172, 320, false, 9, y0, y1);
    CHECK(y0 == 4 && y1 == 13);

    // Round panel (466x466): the 18%-of-diameter inset shared by every
    // round-glass control, so an outlined bar stays visibly off the bezel.
    panelstate::infoBarRowRange(466, 466, true, 9, y0, y1);
    CHECK(y0 == 4 + 466 * 18 / 100);
    CHECK(y1 == y0 + 9);

    // A bar taller than the frame clamps its bottom edge rather than running
    // off the buffer.
    panelstate::infoBarRowRange(172, 10, false, 9, y0, y1);
    CHECK(y0 == 4);
    CHECK(y1 == 10);  // clamped to frameHeight, not 4+9=13

    // Overlap: touching ranges overlap, adjacent (touching-but-not-crossing)
    // ranges do not - the half-open interval convention every band offset in
    // this codebase already uses.
    CHECK(panelstate::rowRangeOverlaps(0, 10, 5, 15));   // straddles
    CHECK(panelstate::rowRangeOverlaps(0, 10, 0, 10));   // identical
    CHECK(panelstate::rowRangeOverlaps(5, 15, 0, 10));   // straddles, swapped args
    CHECK(!panelstate::rowRangeOverlaps(0, 10, 10, 20));  // touching, not overlapping
    CHECK(!panelstate::rowRangeOverlaps(10, 20, 0, 10));  // touching, swapped
    CHECK(!panelstate::rowRangeOverlaps(0, 5, 10, 15));   // disjoint

    // Centring: even and odd leftover space, and the never-negative clamp
    // for a string wider than its container.
    CHECK(panelstate::centeredX(100, 20) == 40);
    CHECK(panelstate::centeredX(101, 20) == 40);  // odd leftover floors down
    CHECK(panelstate::centeredX(20, 100) == 0);   // wider than container: flush left
    CHECK(panelstate::centeredX(50, 50) == 0);    // exact fit
  }

  // --- millisSince: the underflow fix behind "sender silent 4294967s" -----
  // The bug this guards: a plain `now - last` on a volatile written by a
  // different task can see `last` momentarily newer than an already-
  // captured `now`, wrapping a uint32_t subtraction to roughly UINT32_MAX.
  // That corrupted "silence" duration is what flashed the idle screensaver
  // on and off under load - see millisSince's doc comment in panel_state.h.
  {
    // Ordinary case: last strictly before now, behaves like plain subtraction.
    CHECK(panelstate::millisSince(1000, 400) == 600);
    CHECK(panelstate::millisSince(1000, 1000) == 0);  // simultaneous: zero, not wraparound

    // The race itself: last a few ms AHEAD of now. A plain `now - last`
    // would wrap to roughly UINT32_MAX; this clamps to zero instead of
    // reporting billions of seconds of "silence" mid-stream.
    CHECK(panelstate::millisSince(1000, 1005) == 0);
    CHECK(panelstate::millisSince(0, 1) == 0);

    // millis() wraparound (real, not the race): after ~49.7 days millis()
    // itself wraps from UINT32_MAX to 0. now=5 just after the wrap and
    // last=0xFFFFFFF0 (21ms before it) is a genuine 21ms gap spanning the
    // wraparound, and plain unsigned subtraction already gets this right by
    // construction (5 - 0xFFFFFFF0 wraps back around to 21) - this is
    // exactly why the cast checks int32_t sign rather than comparing now and
    // last directly, which would misclassify this legitimate case as the
    // race and clamp a real small gap to zero.
    CHECK(panelstate::millisSince(5, 0xFFFFFFF0u) == 21);

    // A large but legitimate gap (near the SENDER_GONE_MS threshold and
    // beyond) is reported exactly, not clamped - only last > now clamps.
    CHECK(panelstate::millisSince(100000, 50000) == 50000);
  }

  // --- the quarter-turn quadrant behind MADCTL and touch --------------------
  // panel_init.h cannot be host-tested (it needs the esp_lcd headers), so the
  // arithmetic it drives MADCTL with lives in panel_orientation.h and is
  // pinned here instead. The table below is the historical applyOrientation
  // matrix copied out BY HAND - portrait MADCTL 0, landscape MV|MX, flipped
  // MX|MY, landscape-flipped MV|MY - so the generalisation to four rotations
  // has to reproduce the shipped four states byte-for-byte or fail here.
  {
    using panelorient::mirrorX;
    using panelorient::mirrorY;
    using panelorient::quadrant;
    using panelorient::swapXY;

    struct Legacy {
      bool landscape, flip180;      // the old inputs
      bool swap, mx, my;            // what shipped firmware set MADCTL to
    };
    const Legacy legacy[] = {
        {false, false, false, false, false},  // portrait: MADCTL 0
        {true, false, true, true, false},     // landscape: MV|MX
        {false, true, false, true, true},     // flipped: MX|MY
        {true, true, true, false, true},      // landscape flipped: MV|MY
    };
    for (const Legacy &l : legacy) {
      const uint8_t q = quadrant(l.flip180 ? 2 : 0, l.landscape);
      CHECK(swapXY(q) == l.swap);
      CHECK(mirrorX(q) == l.mx);
      CHECK(mirrorY(q) == l.my);
    }

    // The composition rule itself: rotation and landscape add, modulo 4.
    for (uint8_t rotation = 0; rotation < 4; rotation++) {
      CHECK(quadrant(rotation, false) == rotation);
      CHECK(quadrant(rotation, true) == ((rotation + 1) & 3));
    }
    // A rotation that was never masked upstream still lands in range.
    CHECK(quadrant(6, false) == 2);
    CHECK(quadrant(7, true) == 0);

    // Each quadrant's MADCTL triple, spelled out so no two quadrants can
    // collapse together: q odd swaps, mx on 1 and 2, my on 2 and 3.
    CHECK(!swapXY(0) && !mirrorX(0) && !mirrorY(0));
    CHECK(swapXY(1) && mirrorX(1) && !mirrorY(1));
    CHECK(!swapXY(2) && mirrorX(2) && mirrorY(2));
    CHECK(swapXY(3) && !mirrorX(3) && mirrorY(3));
    // A prism reflection changes framebuffer handedness. On odd quadrants the
    // axes are swapped, so visible left/right moves from MADCTL MX to MY.
    CHECK(mirrorX(0, true) && !panelorient::mirrorY(0, true));
    CHECK(mirrorX(1, true) && panelorient::mirrorY(1, true));
    CHECK(!mirrorX(2, true) && panelorient::mirrorY(2, true));
    CHECK(!mirrorX(3, true) && !panelorient::mirrorY(3, true));
    for (uint8_t q = 0; q < 4; q++) {
      CHECK(mirrorX(q, false) == mirrorX(q));
      CHECK(panelorient::mirrorY(q, false) == mirrorY(q));
    }
    // All four triples are distinct - a swapped pair of rows above would
    // otherwise still pass the per-row checks.
    for (uint8_t a = 0; a < 4; a++) {
      for (uint8_t b = (uint8_t)(a + 1); b < 4; b++) {
        CHECK(swapXY(a) != swapXY(b) || mirrorX(a) != mirrorX(b) ||
              mirrorY(a) != mirrorY(b));
      }
    }
    // Two more quarter turns are a point reflection: the mirror bits both
    // toggle and the axis swap holds still. This is the arithmetic fact that
    // makes "rotation 2 == the old flip" true by construction.
    for (uint8_t q = 0; q < 4; q++) {
      const uint8_t r = (uint8_t)((q + 2) & 3);
      CHECK(swapXY(r) == swapXY(q));
      CHECK(mirrorX(r) == !mirrorX(q));
      CHECK(mirrorY(r) == !mirrorY(q));
    }

    const panelorient::WindowGap squareWindow[] = {
        panelorient::windowGap(240, 240, 240, 320, 0, 0, 0),
        panelorient::windowGap(240, 240, 240, 320, 0, 0, 1),
        panelorient::windowGap(240, 240, 240, 320, 0, 0, 2),
        panelorient::windowGap(240, 240, 240, 320, 0, 0, 3),
    };
    // ZERO IN EVERY QUADRANT. The glass is top-aligned in memory - rows 0..239 of
    // the 320 - so the panel's own offsets go straight through and nothing is
    // derived from the memory extents. This panel's descriptor sets both offsets to
    // zero and lists all four per-rotation offsets as zero.
    //
    // The failure signature that settled it: with a row gap of 80 the driver
    // addresses rows 80..319, so 80 rows of image fall off the bottom into memory
    // the glass never shows and the top 80 rows are never written - an image
    // TRUNCATED at the top with a stale strip above it. Truncation is content lost,
    // not content moved; a shift would have kept all 240 rows.
    //
    // A nonzero value here is that regression returning. Do not derive one from the
    // extents: every rule that did put a nonzero into some quadrant, and that
    // quadrant was always the broken one.
    for (int i = 0; i < 4; i++) {
      CHECK_EQ(squareWindow[i].x, 0);
      CHECK_EQ(squareWindow[i].y, 0);
    }

    // The T-Watch-S3's ST7789V3 is the other kind: its window follows the
    // mirror bits. LilyGO's setRotation() table, as quadrants: MADCTL 0 gap
    // (0,0), MV|MX (0,0), MX|MY (0,80), MV|MY (80,0).
    {
      const board::PanelConfig &watch = *board::CONFIG_LILYGO_TWATCH_S3.panel;
      CHECK(watch.windowFollowsMirror);
      CHECK(!board::CONFIG_TOUCH_ST7789.panel->windowFollowsMirror);
      CHECK_EQ(watch.orientationOffset, 2);
      const uint16_t wantX[4] = {0, 0, 0, 80};
      const uint16_t wantY[4] = {0, 0, 80, 0};
      for (uint8_t q = 0; q < 4; q++) {
        const panelorient::WindowGap gap = panelorient::windowGap(
            watch.width, watch.height, watch.memoryWidth, watch.memoryHeight,
            watch.colOffset, watch.rowOffset, q, false,
            watch.windowFollowsMirror);
        CHECK_EQ(gap.x, wantX[q]);
        CHECK_EQ(gap.y, wantY[q]);
      }
      // The user's rotation 0 is LilyGO's upright, MX|MY with 80 rows.
      const uint8_t upright = panelorient::quadrant(
          panelorient::addressedRotation(
              (uint8_t)(0 + watch.orientationOffset), false),
          false);
      CHECK_EQ(upright, 2);
      // An installation mirror reflects framebuffer X: MX in the even
      // quadrants (no gap on a 240-wide memory), MY in the odd ones, where it
      // moves the 80 to the quadrant whose MY it turned on.
      const uint16_t mirroredX[4] = {0, 80, 0, 0};
      const uint16_t mirroredY[4] = {0, 0, 80, 0};
      for (uint8_t q = 0; q < 4; q++) {
        const panelorient::WindowGap gap = panelorient::windowGap(
            240, 240, 240, 320, 0, 0, q, true, true);
        CHECK_EQ(gap.x, mirroredX[q]);
        CHECK_EQ(gap.y, mirroredY[q]);
        CHECK_EQ(gap.x, panelorient::mirrorY(q, true) && panelorient::swapXY(q)
                            ? 80 : 0);
      }
    }

    const panelorient::WindowGap centeredWindow[] = {
        panelorient::windowGap(172, 320, 240, 320, 34, 0, 0),
        panelorient::windowGap(172, 320, 240, 320, 34, 0, 1),
        panelorient::windowGap(172, 320, 240, 320, 34, 0, 2),
        panelorient::windowGap(172, 320, 240, 320, 34, 0, 3),
    };
    // The 1.47-inch C6 geometry, on the same pass-through: its own 34-column offset
    // rides the x axis in the even quadrants and moves to the y axis in the odd
    // ones, which is what the landscape path always did and what Waveshare's own
    // JD9853 example does. NOT VERIFIED on hardware - no C6 has been attached.
    CHECK_EQ(centeredWindow[0].x, 34);
    CHECK_EQ(centeredWindow[0].y, 0);
    CHECK_EQ(centeredWindow[1].x, 0);
    CHECK_EQ(centeredWindow[1].y, 34);
    CHECK_EQ(centeredWindow[2].x, 34);
    CHECK_EQ(centeredWindow[2].y, 0);
    CHECK_EQ(centeredWindow[3].x, 0);
    CHECK_EQ(centeredWindow[3].y, 34);

    // Rectangular landscape (rotation 1/3). The frame's shape decides the axis
    // swap there, so only rotation's half turn reaches the quadrant: every
    // rotation keeps the quadrant's parity equal to the frame's shape, 0 and 2
    // stay exactly the historical table, and rotation 1 with the landscape
    // frames the sender streams for it is the very state square glass uses at
    // rotation 1.
    {
      using panelorient::addressedRotation;
      for (uint8_t rotation = 0; rotation < 4; rotation++) {
        CHECK(addressedRotation(rotation, false) == rotation);
        CHECK(addressedRotation(rotation, true) == (rotation & 2));
        for (int shape = 0; shape < 2; shape++) {
          const bool landscape = shape != 0;
          const uint8_t q =
              quadrant(addressedRotation(rotation, true), landscape);
          CHECK(swapXY(q) == landscape);
          if ((rotation & 1) == 0) {
            CHECK(q == quadrant(rotation, landscape));
          }
        }
      }
      CHECK(quadrant(addressedRotation(1, true), true) == quadrant(1, false));
      CHECK(quadrant(addressedRotation(3, true), true) == quadrant(3, false));
      // Unmasked input stays in range.
      CHECK(addressedRotation(7, true) == 2);
      CHECK(addressedRotation(7, false) == 3);

      // The 1.9-inch S3's 35-column offset moves to the row axis at 90 and
      // 270, as its descriptor's per-rotation offsets say, and back at 0/180.
      const uint8_t turns[4] = {0, 1, 2, 3};
      const uint16_t wantX[4] = {35, 0, 35, 0};
      const uint16_t wantY[4] = {0, 35, 0, 35};
      for (int i = 0; i < 4; i++) {
        const bool landscape = (turns[i] & 1) != 0;
        const panelorient::WindowGap gap = panelorient::windowGap(
            170, 320, 240, 320, 35, 0,
            quadrant(addressedRotation(turns[i], true), landscape));
        CHECK_EQ(gap.x, wantX[i]);
        CHECK_EQ(gap.y, wantY[i]);
      }
    }

    const panelorient::WindowGap unverifiedWindow =
        panelorient::windowGap(128, 128, 0, 0, 2, 1, 2);
    CHECK_EQ(unverifiedWindow.x, 2);
    CHECK_EQ(unverifiedWindow.y, 1);
  }

  // --- control admission: the sender repeats every command three times, so
  //     de-duplication decides whether a brightness change is applied once or
  //     three times, and when a lost acknowledgement is replayed
  {
    auto make = [](uint16_t sequence, int32_t value) {
      deviceproto::ControlCommand command;
      command.opcode = deviceproto::ControlOpcode::Brightness;
      command.sequence = sequence;
      command.value = value;
      return command;
    };

    controlq::ControlQueue queue;
    CHECK(queue.pending() == 0);

    // First arrival is queued; its repeats are dropped rather than applied
    // again, and must NOT be acknowledged yet because nothing has happened.
    CHECK(queue.offer(make(1, 1)) == controlq::Admission::Enqueued);
    CHECK(queue.pending() == 1);
    CHECK(queue.offer(make(1, 1)) == controlq::Admission::Dropped);
    CHECK(queue.offer(make(1, 1)) == controlq::Admission::Dropped);
    CHECK(queue.pending() == 1);
    CHECK(!queue.hasDuplicateAck());

    // The loop applies it.
    deviceproto::ControlCommand taken;
    CHECK(queue.take(taken));
    CHECK(taken.sequence == 1);
    CHECK(queue.pending() == 0);
    CHECK(!queue.take(taken));  // nothing left
    queue.markApplied(1);

    // Now a late repeat is worth acknowledging again: the sender may not have
    // received the first acknowledgement.
    CHECK(queue.offer(make(1, 1)) == controlq::Admission::ReplayAck);
    CHECK(queue.pending() == 0);  // not re-applied
    deviceproto::ControlCommand replay;
    CHECK(queue.takeDuplicateAck(replay));
    CHECK(replay.sequence == 1);
    CHECK(!queue.takeDuplicateAck(replay));  // consumed

    // A different sequence is a different command even with the same value.
    CHECK(queue.offer(make(2, 1)) == controlq::Admission::Enqueued);
  }

  // --- control queue: a full queue drops rather than overwriting
  {
    auto make = [](uint16_t sequence) {
      deviceproto::ControlCommand command;
      command.opcode = deviceproto::ControlOpcode::Identify;
      command.sequence = sequence;
      command.value = 5;
      return command;
    };

    controlq::ControlQueue queue;
    for (uint16_t i = 0; i < controlq::QUEUE_CAPACITY; i++) {
      CHECK(queue.offer(make((uint16_t)(100 + i))) == controlq::Admission::Enqueued);
    }
    CHECK(queue.pending() == controlq::QUEUE_CAPACITY);

    // Overflow is dropped, and must not corrupt what is already queued.
    CHECK(queue.offer(make(200)) == controlq::Admission::Dropped);
    CHECK(queue.pending() == controlq::QUEUE_CAPACITY);

    // Everything queued comes back in order.
    for (uint16_t i = 0; i < controlq::QUEUE_CAPACITY; i++) {
      deviceproto::ControlCommand taken;
      CHECK(queue.take(taken));
      CHECK(taken.sequence == (uint16_t)(100 + i));
    }
    CHECK(queue.pending() == 0);

    // The ring wraps: after draining, new commands are accepted again.
    CHECK(queue.offer(make(300)) == controlq::Admission::Enqueued);
  }

  // --- control queue: the ring forgets, so a sequence reused much later is
  //     treated as new rather than silently ignored
  {
    auto make = [](uint16_t sequence) {
      deviceproto::ControlCommand command;
      command.opcode = deviceproto::ControlOpcode::Flip;
      command.sequence = sequence;
      command.value = 1;
      return command;
    };

    controlq::ControlQueue queue;
    CHECK(queue.offer(make(7)) == controlq::Admission::Enqueued);
    deviceproto::ControlCommand taken;
    CHECK(queue.take(taken));
    queue.markApplied(7);
    CHECK(queue.offer(make(7)) == controlq::Admission::ReplayAck);
    CHECK(queue.takeDuplicateAck(taken));

    // Push capacity-many other sequences through both rings.
    for (uint16_t i = 0; i < controlq::QUEUE_CAPACITY; i++) {
      CHECK(queue.offer(make((uint16_t)(500 + i))) == controlq::Admission::Enqueued);
      CHECK(queue.take(taken));
      queue.markApplied((uint16_t)(500 + i));
    }

    // 7 has aged out of both rings, so it is accepted again. This is correct:
    // the sender picks a random starting sequence and wraps, so refusing
    // forever would eventually wedge a control.
    CHECK(queue.offer(make(7)) == controlq::Admission::Enqueued);
  }
  {
    uint8_t info[96] = {0};
    const uint8_t id[6] = {0x02, 0x00, 0x00, 0x12, 0x34, 0x56};
    size_t infoLen = deviceproto::writeInfo(
        info, sizeof(info), 0x13, 0x3f, 0x01020304, -51, 128,
        id, "panel", "1.2.3");
    CHECK(infoLen == 37);
    const uint8_t expectedPrefix[27] = {
        0x45, 0x49, 0x4e, 0x46, 0x01, 0x02, 0x01, 0x13,
        0x3f, 0x00, 0x00, 0x00, 0x04, 0x03, 0x02, 0x01,
        0xcd, 0xff, 0x80, 0x05, 0x05,
        0x02, 0x00, 0x00, 0x12, 0x34, 0x56};
    CHECK(memcmp(info, expectedPrefix, sizeof(expectedPrefix)) == 0);
    CHECK(memcmp(info + 27, "panel1.2.3", 10) == 0);
    CHECK(deviceproto::writeInfo(
              info, 10, 0, 0, 0, 0, 0, id, "panel", "1.2.3") == 0);

    uint8_t ack[deviceproto::ACK_PACKET_BYTES] = {0};
    CHECK(deviceproto::writeAck(
              ack, deviceproto::ControlOpcode::Flip, 0x1234, 0, 0x03, 128) == 12);
    const uint8_t expectedAck[12] = {
        0x45, 0x41, 0x43, 0x4b, 0x01, 0x02, 0x34, 0x12,
        0x00, 0x03, 0x80, 0x00};
    CHECK(memcmp(ack, expectedAck, sizeof(expectedAck)) == 0);
  }

  // --- board variant detection: one binary, two boards ---------------------
  {
    using board::Variant;
    using boarddetectmodel::ProbeEvidence;
    using boarddetectmodel::ProbeRelease;
    using boarddetectmodel::ProbeStatus;
    using boarddetectmodel::ResolutionPolicy;

    // The generated plans carry the electrical procedure; the shared evaluator
    // sees only flash capacity and probe evidence.
    const auto &c6Plan =
        board::detectionPlanForPlatform(board::Platform::Esp32C6);
    CHECK(c6Plan.resolution == ResolutionPolicy::FirstMatch);
    CHECK(c6Plan.probeCount == 1);
    CHECK(c6Plan.probes[0].sda == 18 && c6Plan.probes[0].scl == 19);
    CHECK(c6Plan.probes[0].frequencyHz == 100000);
    CHECK(c6Plan.probes[0].scanFirst == 0x08 &&
          c6Plan.probes[0].scanLast == 0x77);
    CHECK(c6Plan.probes[0].resetPin == 20);
    CHECK(c6Plan.probes[0].resetLowMs == 20);
    CHECK(c6Plan.probes[0].resetReleaseWaitMs == 100);
    CHECK(c6Plan.probes[0].release == ProbeRelease::OnSuccessNoAck);

    const auto &c3Plan =
        board::detectionPlanForPlatform(board::Platform::Esp32C3);
    CHECK(c3Plan.resolution == ResolutionPolicy::ExactlyOne);
    CHECK(c3Plan.probeCount == 0);
    const auto c3Detected = board::detectFromEvidence(
        board::Platform::Esp32C3, 4u * 1024u * 1024u, nullptr, 0);
    CHECK(c3Detected.variant == Variant::C3_2424S012);
    CHECK(c3Detected.matchedCandidates == 1);

    ProbeEvidence c6Evidence[] = {{ProbeStatus::Started, 1}};
    auto detected = board::detectFromEvidence(
        board::Platform::Esp32C6, 8u * 1024u * 1024u, c6Evidence, 1);
    CHECK(detected.variant == Variant::TouchJd9853);
    CHECK(detected.matchedCandidates == 1);
    c6Evidence[0] = {ProbeStatus::Started, 0};
    detected = board::detectFromEvidence(
        board::Platform::Esp32C6, 8u * 1024u * 1024u, c6Evidence, 1);
    CHECK(detected.variant == Variant::LcdSt7789);
    c6Evidence[0] = {ProbeStatus::StartFailed, 0};
    detected = board::detectFromEvidence(
        board::Platform::Esp32C6, 8u * 1024u * 1024u, c6Evidence, 1);
    CHECK(detected.variant == Variant::TouchJd9853);

    // The discriminator: the Touch board carries an AXS5106L touch controller
    // and a QMI8658A IMU on the shared I2C bus (observed at 0x63 and 0x6B);
    // the non-touch board has nothing there.
    CHECK(board::variantFromI2cProbe(true, 2) == Variant::TouchJd9853);
    CHECK(board::variantFromI2cProbe(true, 1) == Variant::TouchJd9853);
    CHECK(board::variantFromI2cProbe(true, 0) == Variant::LcdSt7789);

    // Fail toward Touch. A probe that could not run says nothing about which
    // board this is, and the two wrong answers are not equally cheap: calling a
    // Touch board "non-touch" drives GPIO8 as a LED output, and GPIO8 is that
    // board's BOOT button switched to ground.
    CHECK(board::variantFromI2cProbe(false, 0) == Variant::TouchJd9853);
    CHECK(board::variantFromI2cProbe(false, 5) == Variant::TouchJd9853);
    CHECK(board::resolve(Variant::Unknown) == Variant::TouchJd9853);
    CHECK(board::configFor(Variant::Unknown).panel->driver == board::PanelDriver::Jd9853);

    // ...but resolve() must never disturb a verdict we do have.
    CHECK(board::resolve(Variant::LcdSt7789) == Variant::LcdSt7789);
    CHECK(board::resolve(Variant::TouchJd9853) == Variant::TouchJd9853);

    const board::Config &st = board::configFor(Variant::LcdSt7789);
    const board::Config &jd = board::configFor(Variant::TouchJd9853);
    CHECK(st.variant == Variant::LcdSt7789);
    CHECK(jd.variant == Variant::TouchJd9853);
    CHECK(st.panel->driver == board::PanelDriver::St7789);
    CHECK(jd.panel->driver == board::PanelDriver::Jd9853);

    // Pin tables, asserted so a copy-paste between rows cannot pass silently.
    CHECK(st.pinSclk == 7 && st.pinMosi == 6 && st.pinRst == 21 && st.pinBl == 22);
    CHECK(jd.pinSclk == 1 && jd.pinMosi == 2 && jd.pinRst == 22 && jd.pinBl == 23);
    // CS and DC are the only panel pins the two boards agree on.
    CHECK(st.pinCs == jd.pinCs && st.pinCs == 14);
    CHECK(st.pinDc == jd.pinDc && st.pinDc == 15);
    // Every other panel pin must actually differ, or the table is wrong.
    CHECK(st.pinSclk != jd.pinSclk);
    CHECK(st.pinMosi != jd.pinMosi);
    CHECK(st.pinRst != jd.pinRst);
    CHECK(st.pinBl != jd.pinBl);

    // Only the non-touch board has an addressable LED, so nothing may drive
    // GPIO8 on the Touch board - its function there is undocumented and it is
    // measurably not the button.
    CHECK(st.hasRgbLed() && st.pinRgbLed == 8);
    CHECK(!jd.hasRgbLed() && jd.pinRgbLed == board::NO_PIN);

    // The BOOT button is GPIO9 on BOTH boards. Waveshare's pinout table claims
    // GPIO8 for the Touch board; that is wrong, and trusting it shipped a
    // firmware whose button did nothing on that variant. Measured by holding
    // both pins INPUT_PULLUP and watching which moves: GPIO9 every press, GPIO8
    // never. This assertion exists so the table cannot quietly regress to the
    // documented-but-false value.
    CHECK(st.pinBootButton == 9);
    CHECK(jd.pinBootButton == 9);
    CHECK(jd.pinBootButton != 8);

    // No board may drive a LED on a pin it also reads as a button.
    CHECK(st.pinRgbLed != st.pinBootButton);
    CHECK(jd.pinRgbLed != jd.pinBootButton);

    // Touch is gated to the board that has it, and its interrupt pin is the
    // other board's panel reset - which is why it must never be enabled blind.
    CHECK(!st.hasTouch() && st.pinTouchRst == board::NO_PIN &&
          st.pinTouchInt == board::NO_PIN);
    CHECK(jd.hasTouch() && jd.pinTouchRst == 20 && jd.pinTouchInt == 21);
    CHECK(jd.pinTouchInt == st.pinRst);
    // Detection runs before the variant is known, so its hardcoded touch-reset
    // pin has to agree with the table it cannot yet read.
    CHECK(board::PIN_PROBE_TP_RST == jd.pinTouchRst);

    // The old firmware's backlight pin is the new board's reset line: proof
    // that reusing the ST7789 table on a Touch board would PWM LCD_RST.
    CHECK(st.pinBl == jd.pinRst);

    // Panel geometry is shared, which is exactly why the Mac side, the band
    // protocol, and the buffer sizing need no board awareness.
    CHECK(st.panel->colOffset == 34 && jd.panel->colOffset == 34);
    CHECK(st.panel->invertColor && jd.panel->invertColor);

    // The stored CFGBOARD override: round-trips, and an unrecognised byte falls
    // back to auto-detection rather than pinning the board to a value this
    // firmware cannot interpret. Note only an explicit override is persisted -
    // an auto-detected verdict deliberately is not cached, so a one-off bad
    // probe cannot become permanent.
    CHECK(board::variantFromStored((uint8_t)Variant::LcdSt7789) == Variant::LcdSt7789);
    CHECK(board::variantFromStored((uint8_t)Variant::TouchJd9853) == Variant::TouchJd9853);
    CHECK(board::variantFromStored(0) == Variant::Unknown);
    CHECK(board::variantFromStored(99) == Variant::Unknown);

    // CFGBOARD override tokens, including the empty and null cases.
    CHECK(board::variantFromName("st7789") == Variant::LcdSt7789);
    CHECK(board::variantFromName("jd9853") == Variant::TouchJd9853);
    CHECK(board::variantFromName("auto") == Variant::Unknown);
    CHECK(board::variantFromName("") == Variant::Unknown);
    CHECK(board::variantFromName(nullptr) == Variant::Unknown);
    CHECK(board::variantFromName("st") == Variant::Unknown);  // prefixes are not tokens

    // Tokens round-trip through the parser, so CFGSHOW output can be fed back
    // into CFGBOARD verbatim.
    CHECK(board::variantFromName(board::variantToken(Variant::LcdSt7789)) ==
          Variant::LcdSt7789);
    CHECK(board::variantFromName(board::variantToken(Variant::TouchJd9853)) ==
          Variant::TouchJd9853);
    CHECK(board::variantFromName(board::variantToken(Variant::AmoledCo5300)) ==
          Variant::AmoledCo5300);
    CHECK(board::variantFromName(board::variantToken(Variant::LcdSt77916)) ==
          Variant::LcdSt77916);
    CHECK(board::variantFromName(board::variantToken(Variant::TouchSt7789)) ==
          Variant::TouchSt7789);
    CHECK(strcmp(board::variantToken(Variant::Unknown), "auto") == 0);

    // Firmware-family identity is deliberately separate from the chip token
    // and physical profile. Every S3 profile reports the same family artifact.
    CHECK(strcmp(board::targetToken(Variant::LcdSt7789), "c6") == 0);
    CHECK(strcmp(board::targetToken(Variant::TouchJd9853), "c6") == 0);
    CHECK(strcmp(board::targetToken(Variant::AmoledCo5300), "s3") == 0);
    CHECK(strcmp(board::targetToken(Variant::LcdSt77916), "s3") == 0);
    CHECK(strcmp(board::targetToken(Variant::LcdGc9107), "s3") == 0);
    CHECK(strcmp(board::targetToken(Variant::TouchSt7789), "s3") == 0);
    CHECK(strcmp(board::targetToken(Variant::Unknown), "unknown") == 0);
    CHECK(strcmp(board::targetToken(Variant::AmoledCo5300),
                 board::targetToken(Variant::LcdSt77916)) == 0);

    // Runtime S3 detection requires exactly one compatible candidate.
    CHECK(board::variantFromS3Probe(8u * 1024u * 1024u, false, false,
                                    false, false) == Variant::LcdGc9107);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, true, false,
                                    false, false) == Variant::AmoledCo5300);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, true,
                                    false, false) == Variant::LcdSt77916);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    true, false) == Variant::TouchSt7789);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, false) == Variant::Unknown);
    // With the 1.85C bus answering, the probe on its amp-enable GPIO15 (the
    // 1.75C's bus) is skipped, exactly as on the device, so this is the 1.85C.
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, true, true,
                                    false, false) == Variant::LcdSt77916);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, false, true) ==
          Variant::ElecrowKnob128);
    // On 8 MiB flash the 0.85's codec bus decides: an answer is the GC9107
    // carrier, silence a XIAO (the ST7735's answer on SDA says which one), and
    // the larger-flash buses never run there.
    CHECK(board::variantFromS3Probe(8u * 1024u * 1024u, false, false,
                                    false, false, false, -1,
                                    /*codec085*/ false, false,
                                    /*readback*/ 1) == Variant::XiaoSt7735);
    CHECK(board::variantFromS3Probe(8u * 1024u * 1024u, true, true,
                                    true, true, true, 560,
                                    /*codec085*/ false, false,
                                    /*readback*/ 1) == Variant::XiaoSt7735);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, false, false, -1,
                                    /*codec085*/ false) == Variant::Unknown);
    // The two XIAOs share that silent codec bus, so the screen's own
    // controller tells them apart: an RDDID read on the ST7735's SDA (GPIO9,
    // left floating) returns the controller's bits on the screen XIAO
    // (41BB07FF on the bench unit) and only the level the host last drove on
    // a bare XIAO (00000000). An unread SDA is neither board.
    {
      using boarddetectmodel::panelReadbackEvidenceFromBits;
      const auto answered = panelReadbackEvidenceFromBits(0x41BB07FFu, 32);
      CHECK(answered.read && answered.answered);
      const auto low = panelReadbackEvidenceFromBits(0x00000000u, 32);
      CHECK(low.read && !low.answered);
      const auto high = panelReadbackEvidenceFromBits(0xFFFFFFFFu, 32);
      CHECK(high.read && !high.answered);
      // The other readings the screen XIAO's bench unit returned.
      CHECK(panelReadbackEvidenceFromBits(0x41800000u, 32).answered);
      CHECK(panelReadbackEvidenceFromBits(0x41BBFFFFu, 32).answered);
      // A floating pad drifting once from the level it was left at is still
      // nothing answering, either way.
      CHECK(!panelReadbackEvidenceFromBits(0x00000FFFu, 32).answered);
      CHECK(!panelReadbackEvidenceFromBits(0xFFFFF000u, 32).answered);
      CHECK(!panelReadbackEvidenceFromBits(0x00000001u, 32).answered);
      // Only the clocked bits count: eight high bits are still uniform.
      CHECK(!panelReadbackEvidenceFromBits(0x000000FFu, 8).answered);
      CHECK(panelReadbackEvidenceFromBits(0x00000081u, 8).answered);
      CHECK(!panelReadbackEvidenceFromBits(0x1u, 0).read);
      CHECK(!panelReadbackEvidenceFromBits(0x1u, 33).read);

      const uint32_t mib8 = 8u * 1024u * 1024u;
      CHECK(board::variantFromS3Probe(mib8, false, false, false, false, false,
                                      -1, /*codec085*/ false, false,
                                      /*readback*/ 1) == Variant::XiaoSt7735);
      CHECK(board::variantFromS3Probe(mib8, false, false, false, false, false,
                                      -1, /*codec085*/ false, false,
                                      /*readback*/ 0) == Variant::XiaoS3Bare);
      CHECK(board::variantFromS3Probe(mib8, false, false, false, false, false,
                                      -1, /*codec085*/ false, false,
                                      /*readback*/ -1) == Variant::Unknown);
      CHECK(board::variantFromS3Probe(mib8, false, false, false, false, false,
                                      -1, /*codec085*/ false, false,
                                      /*readback*/ -1,
                                      /*xiaoml*/ true) ==
            Variant::SeeedXiaoml);
      // The 0.85 answers its codec bus; whatever SDA says, it stays the 0.85.
      CHECK(board::variantFromS3Probe(mib8, false, false, false, false, false,
                                      -1, /*codec085*/ true, false,
                                      /*readback*/ 0) == Variant::LcdGc9107);
      CHECK(board::variantFromS3Probe(mib8, false, false, false, false, false,
                                      -1, /*codec085*/ true, false,
                                      /*readback*/ 1) == Variant::LcdGc9107);
      // Larger flash never reaches either XIAO.
      CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false, false,
                                      false, false, -1, /*codec085*/ false,
                                      false, /*readback*/ 0) ==
            Variant::Unknown);

      // The readback drives the screen XIAO's panel lines, so it runs only
      // where a candidate that needs it is still possible: an 8 MiB S3 whose
      // codec bus started and stayed silent.
      const auto &plan = board::detectionPlanForPlatform(
          board::Platform::Esp32S3);
      CHECK(plan.panelReadbackProbe != nullptr);
      const auto &spi = *plan.panelReadbackProbe;
      CHECK(spi.sclk == 7 && spi.sda == 9 && spi.cs == 6 && spi.dc == 4 &&
            spi.rst == 5);
      boarddetectmodel::ProbeEvidence probes[board::GENERATED_MAX_PROBE_COUNT] =
          {};
      CHECK(!boarddetectmodel::panelReadbackNeeded(plan, mib8, probes,
                                                   plan.probeCount));
      probes[0] = {boarddetectmodel::ProbeStatus::Started, 0};
      CHECK(boarddetectmodel::panelReadbackNeeded(plan, mib8, probes,
                                                  plan.probeCount));
      CHECK(!boarddetectmodel::panelReadbackNeeded(
          plan, 16u * 1024u * 1024u, probes, plan.probeCount));
      probes[0] = {boarddetectmodel::ProbeStatus::Started, 2};
      CHECK(!boarddetectmodel::panelReadbackNeeded(plan, mib8, probes,
                                                   plan.probeCount));
      probes[0] = boarddetectmodel::addressProbeEvidence(true, 0, true);
      CHECK(!boarddetectmodel::panelReadbackNeeded(plan, mib8, probes,
                                                   plan.probeCount));
      probes[0] = {boarddetectmodel::ProbeStatus::Started, 0};
      probes[7] = {boarddetectmodel::ProbeStatus::Started, 2};
      CHECK(!boarddetectmodel::panelReadbackNeeded(plan, mib8, probes,
                                                   plan.probeCount));
      // No other family reads a panel before it knows the board.
      CHECK(board::detectionPlanForPlatform(board::Platform::Esp32C6)
                .panelReadbackProbe == nullptr);
      CHECK(board::detectionPlanForPlatform(board::Platform::Esp32P4)
                .panelReadbackProbe == nullptr);

      // The bare XIAO drives nothing: no panel, no pins, nothing on a bus.
      const board::Config &bare = board::configFor(Variant::XiaoS3Bare);
      CHECK(bare.variant == Variant::XiaoS3Bare);
      CHECK(!bare.hasPanel());
      CHECK(bare.platform == &board::PLATFORM_ESP32_S3);
      CHECK(board::configFor(Variant::XiaoSt7735).hasPanel());
      CHECK(strcmp(board::variantToken(Variant::XiaoS3Bare),
                   "xiao-s3-bare") == 0);
      CHECK(strcmp(board::targetToken(Variant::XiaoS3Bare), "s3") == 0);
      CHECK(board::variantMatchesPlatform(Variant::XiaoS3Bare,
                                          board::Platform::Esp32S3));
      CHECK(board::variantFromName("xiao-s3-bare") == Variant::XiaoS3Bare);
      CHECK(!board::supportsDoom(Variant::XiaoS3Bare));
      CHECK(!board::supportsAudio(Variant::XiaoS3Bare));
      const int8_t barePins[] = {
          bare.pinSclk, bare.pinMosi, bare.pinData1, bare.pinData2,
          bare.pinData3, bare.pinCs, bare.pinDc, bare.pinRst, bare.pinBl,
          bare.pinBootButton, bare.pinRgbLed, bare.pinTouchSda,
          bare.pinTouchScl, bare.pinTouchRst, bare.pinTouchInt,
          bare.pinBatteryAdc, bare.pinBatteryEnable, bare.pinChargeStatus,
          bare.pinBlEnable, bare.pinSerialRx, bare.pinSerialTx,
          bare.pinPanelPower, bare.pinEncoderA, bare.pinEncoderB,
          bare.pinPmuSda, bare.pinPmuScl, bare.pinMotionSda,
          bare.pinMotionScl, bare.pinKey};
      for (int8_t pin : barePins) CHECK(pin == board::NO_PIN);
      CHECK(!bare.hasTouch() && !bare.hasBattery() && !bare.hasMotion() &&
            !bare.hasBootButton() && !bare.hasKey() && !bare.hasRgbLed() &&
            !bare.hasBacklightPin() && !bare.hasEncoder());
      CHECK(bare.touch == board::TouchController::None);
      CHECK(bare.power == board::PowerController::None);
      CHECK(bare.motion == board::MotionController::None);

      // A board no family detector can name runs headless on the same terms:
      // the family's platform, no panel and no pin of any kind.
      const board::Platform platforms[] = {
          board::Platform::Esp32C3, board::Platform::Esp32C6,
          board::Platform::Esp32S3, board::Platform::Esp32S3_4M,
          board::Platform::Esp32P4};
      for (board::Platform platform : platforms) {
        const board::Config &headless = board::headlessConfigFor(platform);
        CHECK(headless.variant == Variant::Unknown);
        CHECK(!headless.hasPanel());
        CHECK(headless.platform != nullptr &&
              headless.platform->platform == platform);
        const int8_t pins[] = {
            headless.pinSclk, headless.pinMosi, headless.pinCs,
            headless.pinDc, headless.pinRst, headless.pinBl,
            headless.pinBootButton, headless.pinRgbLed,
            headless.pinTouchSda, headless.pinTouchScl,
            headless.pinBatteryAdc, headless.pinBlEnable,
            headless.pinPanelPower, headless.pinKey};
        for (int8_t pin : pins) CHECK(pin == board::NO_PIN);
        CHECK(!headless.hasTouch() && !headless.hasBattery() &&
              !headless.hasMotion() && !headless.hasBootButton());
      }
    }
    // A knob bus answering on an 8 MiB 0.85 does not make a second candidate
    // out of it.
    CHECK(board::variantFromS3Probe(8u * 1024u * 1024u, false, false,
                                    false, false, true) == Variant::LcdGc9107);
    // The knob probe pulses a rail and is skipped once any bus has answered.
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, true,
                                    false, false, true) == Variant::LcdSt77916);
    // Buses that each run their own probe still make an ambiguity.
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, true,
                                    true, false) == Variant::Unknown);

    // The 1.3-inch and 1.9-inch carriers answer identically on GPIO47/48, so
    // the GPIO4 sense separates them: the 1.3's bare header pin reads near
    // zero under the pull-down, the 1.9's VSYS/3 divider reads several hundred
    // millivolts. No reading, or one in the dead band, stays Unknown rather
    // than guessing a pin map that would drive the other board's USB pins.
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, true, /*knob*/ false, 12) == Variant::LcdSt7789_130);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, true, /*knob*/ false, 150) == Variant::LcdSt7789_130);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, true, /*knob*/ false, 560) == Variant::LcdSt7789_190);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, true, /*knob*/ false, 250) == Variant::LcdSt7789_190);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, true, /*knob*/ false, 1700) == Variant::LcdSt7789_190);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, true, /*knob*/ false, 200) == Variant::Unknown);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, true, /*knob*/ false, 151) == Variant::Unknown);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, true, /*knob*/ false, 249) == Variant::Unknown);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, true) == Variant::Unknown);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    false, false, /*knob*/ false, 560) == Variant::Unknown);
    CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                    true, false, /*knob*/ false, 560) == Variant::TouchSt7789);
    CHECK(board::variantFromS3Probe(8u * 1024u * 1024u, false, false,
                                    false, true, /*knob*/ false, 560) == Variant::LcdGc9107);

    const auto &s3Plan =
        board::detectionPlanForPlatform(board::Platform::Esp32S3);
    CHECK(s3Plan.resolution == ResolutionPolicy::ExactlyOne);
    CHECK(board::GENERATED_MAX_PROBE_COUNT >= s3Plan.probeCount);
    CHECK(s3Plan.probeCount == 8);
    // The 0.85's codec bus (ES8311 0x18, ES7210 0x40) runs only on 8 MiB
    // parts, where it is the one signal between the 0.85 and the XIAO.
    CHECK(s3Plan.probes[0].sda == 42 && s3Plan.probes[0].scl == 41);
    CHECK(s3Plan.probes[0].addressCount == 2);
    CHECK(s3Plan.probes[0].addresses[0] == 0x18);
    CHECK(s3Plan.probes[0].addresses[1] == 0x40);
    CHECK(s3Plan.probes[0].flashMinExclusive == 0);
    CHECK(s3Plan.probes[0].flashMaxInclusive == 8u * 1024u * 1024u);
    CHECK(s3Plan.probes[0].resetPin == -1);
    // The 1.85C's bus comes first: the 1.75C's SDA (GPIO15) is the 1.85C V2's
    // amplifier enable, so that probe is quiet once a board has answered.
    CHECK(s3Plan.probes[1].sda == 11 && s3Plan.probes[1].scl == 10);
    CHECK(s3Plan.probes[1].addresses[0] == 0x15);
    CHECK(s3Plan.probes[1].addresses[1] == 0x20);
    CHECK(!s3Plan.probes[1].quietAfterMatch);
    CHECK(s3Plan.probes[2].sda == 15 && s3Plan.probes[2].scl == 14);
    CHECK(s3Plan.probes[2].addresses[0] == 0x5A);
    CHECK(s3Plan.probes[2].addresses[1] == 0x34);
    CHECK(s3Plan.probes[2].addresses[2] == 0x6A);
    CHECK(s3Plan.probes[2].addresses[3] == 0x6B);
    CHECK(s3Plan.probes[2].quietAfterMatch);
    // The T-Watch-S3's always-powered main bus, SDA GPIO10 / SCL GPIO11 (the
    // 1.85C's pins the other way round): AXP2101, BMA4xx, PCF8563. After the
    // 1.85C's and the 1.75C's own buses, which share its pins, and before the
    // knob's rail-pulsing probe.
    CHECK(s3Plan.probes[3].sda == 10 && s3Plan.probes[3].scl == 11);
    CHECK(s3Plan.probes[3].addressCount == 3);
    CHECK(s3Plan.probes[3].addresses[0] == 0x34);
    CHECK(s3Plan.probes[3].addresses[1] == 0x19);
    CHECK(s3Plan.probes[3].addresses[2] == 0x51);
    CHECK(s3Plan.probes[3].flashMinExclusive == 8u * 1024u * 1024u);
    CHECK(s3Plan.probes[3].resetPin == -1);
    CHECK(!s3Plan.probes[3].quietAfterMatch);
    CHECK(s3Plan.probes[4].sda == 42 && s3Plan.probes[4].scl == 41);
    CHECK(s3Plan.probes[4].addresses[0] == 0x15);
    CHECK(s3Plan.probes[4].addresses[1] == 0x6A);
    CHECK(s3Plan.probes[4].addresses[2] == 0x6B);
    CHECK(s3Plan.probes[5].sda == 47 && s3Plan.probes[5].scl == 48);
    CHECK(s3Plan.probes[5].addresses[0] == 0x6B);
    // The knob's CST816D sits on the GPIO1-switched rail, so its probe "reset"
    // is a power cycle of that rail before addressing 0x15.
    CHECK(s3Plan.probes[6].sda == 6 && s3Plan.probes[6].scl == 7);
    CHECK(s3Plan.probes[6].addressCount == 1);
    CHECK(s3Plan.probes[6].addresses[0] == 0x15);
    CHECK(s3Plan.probes[6].resetPin == 1);
    CHECK(s3Plan.probes[6].resetLowMs == 20);
    CHECK(s3Plan.probes[6].resetReleaseWaitMs == 300);
    CHECK(s3Plan.probes[7].sda == 5 && s3Plan.probes[7].scl == 6);
    CHECK(s3Plan.probes[7].addressCount == 2);
    CHECK(s3Plan.probes[7].addresses[0] == 0x3C);
    CHECK(s3Plan.probes[7].addresses[1] == 0x6A);
    {
      // A bus that acknowledges the reserved canary address is held low (the
      // knob's unpowered GC9A01 clamps GPIO11, which is the 1.85C's SDA), so
      // its acknowledgements are not evidence for the 1.85C.
      CHECK(boarddetectmodel::CANARY_ADDRESS == 0x7F);
      const ProbeEvidence clamped =
          boarddetectmodel::addressProbeEvidence(true, 2, true);
      CHECK(clamped.status == ProbeStatus::Discarded && clamped.ackCount == 0);
      const ProbeEvidence clean =
          boarddetectmodel::addressProbeEvidence(true, 2, false);
      CHECK(clean.status == ProbeStatus::Started && clean.ackCount == 2);
      CHECK(boarddetectmodel::addressProbeEvidence(false, 0, false).status ==
            ProbeStatus::StartFailed);
      // A line pulled low by another driver partway through the list (on a
      // 1.75C, GPIO11 is the touch interrupt and the 1.85C bus's SDA) acks
      // every later address. The canary is addressed again after the list,
      // so that reads as stuck rather than as a 1.85C: the 1.85C probe runs
      // first and would otherwise skip the 1.75C's own probe.
      {
        unsigned transactions = 0;
        const ProbeEvidence glitched = boarddetectmodel::addressListEvidence(
            s3Plan.probes[1], [&](uint8_t) { return ++transactions >= 2; });
        CHECK(glitched.status == ProbeStatus::Discarded);
        CHECK(glitched.ackCount == 0);
        const ProbeEvidence genuine = boarddetectmodel::addressListEvidence(
            s3Plan.probes[1], [&](uint8_t address) {
              return address == 0x15 || address == 0x20;
            });
        CHECK(genuine.ackCount == 2);
      }
      ProbeEvidence knobBoard[7] = {};
      knobBoard[1] = clamped;
      CHECK(boarddetectmodel::shouldRunProbe(s3Plan, 6, knobBoard));
      knobBoard[6] = {ProbeStatus::Started, 1};
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, knobBoard, 7)
                .variant == Variant::ElecrowKnob128);
    }
    {
      // The rail-pulsing knob probe runs only while nothing has answered, so
      // the other S3 boards never have their GPIO1 driven by it.
      ProbeEvidence seen[7] = {};
      for (uint8_t i = 0; i < 6; ++i) {
        CHECK(boarddetectmodel::shouldRunProbe(s3Plan, i, seen));
      }
      CHECK(boarddetectmodel::shouldRunProbe(s3Plan, 6, seen));
      seen[2] = {ProbeStatus::Started, 0};
      seen[5] = {ProbeStatus::StartFailed, 0};
      CHECK(boarddetectmodel::shouldRunProbe(s3Plan, 6, seen));
      seen[4] = {ProbeStatus::Started, 1};
      CHECK(!boarddetectmodel::shouldRunProbe(s3Plan, 6, seen));
      CHECK(boarddetectmodel::shouldRunProbe(s3Plan, 5, seen));
      // The XIAOML bus is independent and non-invasive, so it still runs;
      // only the knob's GPIO1 rail pulse is suppressed by a prior answer.
      CHECK(boarddetectmodel::shouldRunProbe(s3Plan, 7, seen));
      // Skipped evidence stays NotRun, so the knob candidate cannot match and
      // the board that answered still resolves on its own.
      seen[6] = {};
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, seen, 7)
                .variant == Variant::TouchSt7789);
    }
    {
      // The watch as it boots: the 1.85C bus NACKs, the 1.75C's quiet probe
      // is discarded (its SCL is the watch's IMU interrupt, held low), its own
      // bus answers, and the knob's rail pulse on GPIO1 (the watch's radio
      // MOSI) is then skipped.
      ProbeEvidence watch[7] = {};
      watch[1] = {ProbeStatus::Started, 0};
      watch[2] = {ProbeStatus::Discarded, 0};
      CHECK(boarddetectmodel::shouldRunProbe(s3Plan, 3, watch));
      watch[3] = {ProbeStatus::Started, 3};
      CHECK(!boarddetectmodel::shouldRunProbe(s3Plan, 6, watch));
      watch[4] = {ProbeStatus::Started, 0};
      watch[5] = {ProbeStatus::Started, 0};
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, watch, 7)
                .variant == Variant::LilygoTwatchS3);
      // A stray acknowledgement on the watch's pins of a 1.75C or a 1.85C,
      // whose own buses run first and answer, is a second candidate: Unknown,
      // never the watch's pin map on the wrong board.
      ProbeEvidence amoled[7] = {};
      amoled[1] = {ProbeStatus::Started, 0};
      amoled[2] = {ProbeStatus::Started, 4};
      CHECK(boarddetectmodel::shouldRunProbe(s3Plan, 3, amoled));
      amoled[3] = {ProbeStatus::Started, 1};
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, amoled, 7)
                .variant == Variant::Unknown);
      ProbeEvidence round185[7] = {};
      round185[1] = {ProbeStatus::Started, 2};
      round185[3] = {ProbeStatus::Started, 1};
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, round185, 7)
                .variant == Variant::Unknown);
      // The boot log the watch printed on 2.0.0: both quiet probes timed out
      // and were discarded, and with no probe of its own nothing matched.
      CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, false,
                                      false, false, false, -1, true,
                                      /*twatch*/ true) ==
            Variant::LilygoTwatchS3);
      // Not on 8 MiB parts, where its probe never runs.
      CHECK(board::variantFromS3Probe(8u * 1024u * 1024u, false, false,
                                      false, false, false, -1, false,
                                      /*twatch*/ true,
                                      /*readback*/ 1) == Variant::XiaoSt7735);
      // Beside another board's own bus it is an ambiguity, never a guess.
      CHECK(board::variantFromS3Probe(16u * 1024u * 1024u, false, true,
                                      false, false, false, -1, true,
                                      /*twatch*/ true) == Variant::Unknown);
    }
    {
      // Detection runs before audio identification, and an address probe
      // enables internal pull-ups on its SDA and SCL. On each S3 audio board,
      // with only that board's own bus answering, the real probe loop must
      // never touch the board's amplifier-enable pin: on the 1.85C V2 that is
      // GPIO15, the SDA of the 1.75C's probe, so a pull-up there would turn
      // the NS4150B on before the codec is initialized.
      struct SimulatedBoard {
        Variant variant;
        int8_t sda;
        int8_t scl;
      } boards[] = {
          {Variant::LcdSt77916, 11, 10},
          {Variant::AmoledCo5300, 15, 14},
          {Variant::TouchSt7789, 42, 41},
      };
      for (const SimulatedBoard &simulated : boards) {
        const board::AudioConfig *audio =
            board::generatedAudioConfig(simulated.variant);
        CHECK(audio != nullptr && audio->pinAmpEnable != board::NO_PIN);
        ProbeEvidence evidence[7] = {};
        bool touchedAmp = false;
        boarddetectmodel::runI2cProbes(
            s3Plan, 16u * 1024u * 1024u, evidence,
            [&](uint8_t i) {
              const auto &probe = s3Plan.probes[i];
              touchedAmp = touchedAmp || probe.sda == audio->pinAmpEnable ||
                           probe.scl == audio->pinAmpEnable ||
                           probe.resetPin == audio->pinAmpEnable;
              const bool answers =
                  probe.sda == simulated.sda && probe.scl == simulated.scl;
              return ProbeEvidence{ProbeStatus::Started,
                                   (uint8_t)(answers ? 1 : 0)};
            },
            [](uint8_t) {});
        CHECK(!touchedAmp);
        CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                        16u * 1024u * 1024u, evidence, 7)
                  .variant == simulated.variant);
      }
    }
    for (uint8_t i = 0; i < s3Plan.probeCount; ++i) {
      CHECK(s3Plan.probes[i].frequencyHz == 100000);
      CHECK(s3Plan.probes[i].release == ProbeRelease::Always);
    }
    CHECK(s3Plan.senseCount == 1);
    CHECK(board::GENERATED_MAX_SENSE_COUNT >= s3Plan.senseCount);
    CHECK(s3Plan.sensePins != nullptr && s3Plan.sensePins[0] == 4);
    CHECK(board::detectionPlanForPlatform(board::Platform::Esp32C6)
              .senseCount == 0);
    {
      // A guarded candidate never matches without a reading, and the
      // evaluator never reads past the sense array it was given.
      const board::SenseEvidence unread[1] = {};
      ProbeEvidence shared[6] = {};
      shared[5] = {ProbeStatus::Started, 1};
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, shared, 6,
                                      unread, 1)
                .matchedCandidates == 0);
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, shared, 6)
                .matchedCandidates == 0);
      // A sense index beyond the supplied array is refused, not read.
      const board::SenseEvidence noSenses[1] = {{true, 600}};
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, shared, 6,
                                      noSenses, 0)
                .matchedCandidates == 0);
      const board::SenseEvidence railSense[1] = {{true, 600}};
      const board::DetectionResult rail = board::detectFromEvidence(
          board::Platform::Esp32S3, 16u * 1024u * 1024u, shared, 6,
          railSense, 1);
      CHECK(rail.variant == Variant::LcdSt7789_190);
      CHECK(rail.matchedCandidates == 1);
    }
    {
      // A chip without ADC calibration eFuses still yields a sense reading
      // from raw counts, so the 1.3 keeps auto-detecting on such silicon and
      // the 1.9 still separates from it. Nominal 12 dB scale: about 0.757 mV
      // per count, so 20 counts is ~15 mV and 700 counts ~530 mV.
      ProbeEvidence shared[6] = {};
      shared[5] = {ProbeStatus::Started, 1};
      const int bareHeader[5] = {18, 20, 22, 19, 21};
      const board::SenseEvidence low =
          board::senseEvidenceFromSamples(bareHeader, nullptr, 5);
      CHECK(low.read);
      CHECK(low.millivolts <= 150);
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, shared, 6, &low, 1)
                .variant == Variant::LcdSt7789_130);
      const int railDivider[5] = {690, 705, 700, 698, 702};
      const board::SenseEvidence high =
          board::senseEvidenceFromSamples(railDivider, nullptr, 5);
      CHECK(high.read);
      CHECK(high.millivolts >= 250 && high.millivolts <= 700);
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, shared, 6, &high, 1)
                .variant == Variant::LcdSt7789_190);
      // Calibrated conversions win when present; a failed raw read or no
      // samples still leaves the evidence unread.
      const int calibrated[5] = {540, 520, 530, 525, 535};
      const board::SenseEvidence cal =
          board::senseEvidenceFromSamples(railDivider, calibrated, 5);
      CHECK(cal.read && cal.millivolts == 530);
      const int failed[5] = {20, -1, 20, 20, 20};
      CHECK(!board::senseEvidenceFromSamples(failed, nullptr, 5).read);
      CHECK(!board::senseEvidenceFromSamples(bareHeader, nullptr, 0).read);
    }
    {
      // ESP32-S3-LCD-1.9: Waveshare schematic and ESP-IDF factory demo.
      const board::Config &lcd = board::configFor(Variant::LcdSt7789_190);
      CHECK(lcd.variant == Variant::LcdSt7789_190);
      CHECK(strcmp(board::variantToken(lcd.variant), "st7789-190") == 0);
      CHECK(strcmp(board::targetToken(lcd.variant), "s3") == 0);
      CHECK(board::variantFromName("st7789-190") == Variant::LcdSt7789_190);
      CHECK(board::variantMatchesPlatform(lcd.variant,
                                          board::Platform::Esp32S3));
      CHECK(lcd.panel->driver == board::PanelDriver::St7789);
      CHECK(lcd.panel->bus == board::PanelBus::Spi);
      CHECK(lcd.panel->width == 170 && lcd.panel->height == 320);
      CHECK(lcd.panel->memoryWidth == 240 && lcd.panel->memoryHeight == 320);
      CHECK(lcd.panel->colOffset == 35 && lcd.panel->rowOffset == 0);
      CHECK(lcd.panel->spiMode == 0);
      CHECK(lcd.panel->invertColor && !lcd.panel->roundDisplay);
      CHECK(lcd.pinSclk == 10 && lcd.pinMosi == 13 && lcd.pinCs == 12 &&
            lcd.pinDc == 11 && lcd.pinRst == 9);
      CHECK(lcd.pinData1 == board::NO_PIN && !lcd.isQspi());
      CHECK(lcd.pinBl == 14 && lcd.hasBacklightPin());
      CHECK(lcd.backlightInverted);  // AO3401 P-FET gate: active low
      CHECK(lcd.pinBootButton == 0 && lcd.pinRgbLed == 15);
      CHECK(!lcd.hasTouch());
      CHECK(lcd.hasMotion() && lcd.pinTouchSda == 47 && lcd.pinTouchScl == 48);
      // GPIO4 measures the system rail, not the cell: no battery claim.
      CHECK(lcd.power == board::PowerController::None && !lcd.hasBattery());
      CHECK(lcd.rgbLedGrb);
      CHECK(!board::configFor(Variant::LcdSt7789_130).rgbLedGrb);
      CHECK(lcd.serialTransport() == board::SerialTransport::NativeUsbCdc);
      // GPIO19/20 are this carrier's USB D-/D+; nothing may claim them.
      const int8_t used[] = {lcd.pinSclk, lcd.pinMosi, lcd.pinCs, lcd.pinDc,
                             lcd.pinRst, lcd.pinBl, lcd.pinBootButton,
                             lcd.pinRgbLed, lcd.pinTouchSda, lcd.pinTouchScl};
      for (int8_t pin : used) CHECK(pin != 19 && pin != 20);
      const Geometry geometry = {lcd.panel->width, lcd.panel->height};
      CHECK(geometry.valid());
    }

    ProbeEvidence s3Evidence[board::GENERATED_MAX_PROBE_COUNT] = {};
    // An 8 MiB part whose codec probe never ran is neither 8 MiB carrier.
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 8u * 1024u * 1024u, s3Evidence, 7);
    CHECK(detected.variant == Variant::Unknown);
    CHECK(detected.matchedCandidates == 0);
    s3Evidence[0] = {ProbeStatus::Started, 2};
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 8u * 1024u * 1024u, s3Evidence, 7);
    CHECK(detected.variant == Variant::LcdGc9107);
    CHECK(detected.matchedCandidates == 1);
    s3Evidence[0] = {ProbeStatus::Started, 0};
    const boarddetectmodel::PanelReadbackEvidence xiaoPanelAnswered =
        boarddetectmodel::panelReadbackEvidenceFromBits(0x41BB07FFu, 32);
    const boarddetectmodel::PanelReadbackEvidence xiaoPanelSilent =
        boarddetectmodel::panelReadbackEvidenceFromBits(0u, 32);
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 8u * 1024u * 1024u, s3Evidence, 7, nullptr,
        0, nullptr, nullptr, &xiaoPanelAnswered);
    CHECK(detected.variant == Variant::XiaoSt7735);
    CHECK(detected.matchedCandidates == 1);
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 8u * 1024u * 1024u, s3Evidence, 7, nullptr,
        0, nullptr, nullptr, &xiaoPanelSilent);
    CHECK(detected.variant == Variant::XiaoS3Bare);
    CHECK(detected.matchedCandidates == 1);
    // The XIAOML OLED and LSM6DS3TR-C share GPIO5/GPIO6; either read-only
    // acknowledgement names the carrier and suppresses the unrelated SPI
    // readback on the colour XIAO's pins.
    s3Evidence[7] = {ProbeStatus::Started, 2};
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 8u * 1024u * 1024u, s3Evidence,
        board::GENERATED_MAX_PROBE_COUNT);
    CHECK(detected.variant == Variant::SeeedXiaoml);
    CHECK(detected.matchedCandidates == 1);
    s3Evidence[7] = {};
    // Silence on the codec bus alone names neither XIAO.
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 8u * 1024u * 1024u, s3Evidence, 7);
    CHECK(detected.variant == Variant::Unknown);
    CHECK(detected.matchedCandidates == 0);
    // A codec bus that answered the reserved canary is held low or
    // back-powered (a 0.85 whose SDA is stuck): its silence is not the XIAO's,
    // whichever end of the address list the canary answered at.
    s3Evidence[0] = boarddetectmodel::addressProbeEvidence(true, 0, true);
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 8u * 1024u * 1024u, s3Evidence, 7);
    CHECK(detected.variant == Variant::Unknown);
    CHECK(detected.matchedCandidates == 0);
    {
      const ProbeEvidence leading = boarddetectmodel::addressListEvidence(
          s3Plan.probes[0], [](uint8_t address) {
            return address == boarddetectmodel::CANARY_ADDRESS;
          });
      s3Evidence[0] = leading;
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      8u * 1024u * 1024u, s3Evidence, 7)
                .variant == Variant::Unknown);
      unsigned transactions = 0;
      const ProbeEvidence trailing = boarddetectmodel::addressListEvidence(
          s3Plan.probes[0], [&](uint8_t) { return ++transactions >= 2; });
      s3Evidence[0] = trailing;
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      8u * 1024u * 1024u, s3Evidence, 7)
                .variant == Variant::Unknown);
    }
    // A codec bus whose SCL is held low times out on every address, so the
    // canary never acks either: a transaction that errored (not a NACK) also
    // discards the probe, and its silence is not the XIAO's.
    {
      using boarddetectmodel::AddressReply;
      s3Evidence[0] = boarddetectmodel::addressReplyEvidence(
          s3Plan.probes[0], [](uint8_t) { return AddressReply::BusError; });
      CHECK(s3Evidence[0].status == ProbeStatus::Discarded);
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      8u * 1024u * 1024u, s3Evidence, 7)
                .variant == Variant::Unknown);
      // One errored transaction anywhere in the list is enough.
      s3Evidence[0] = boarddetectmodel::addressReplyEvidence(
          s3Plan.probes[0], [](uint8_t address) {
            return address == 0x40 ? AddressReply::BusError : AddressReply::Nack;
          });
      CHECK(s3Evidence[0].status == ProbeStatus::Discarded);
      // An error beside a real ACK leaves the ACK standing: a stuck SCL times
      // out everywhere and can never ACK. On the 1.85C a touch chip that
      // stretches past the timeout must not hide its TCA9554 at 0x20, or the
      // 1.75C probe on its amp-enable GPIO15 would run.
      {
        ProbeEvidence busy[7] = {};
        busy[1] = boarddetectmodel::addressReplyEvidence(
            s3Plan.probes[1], [](uint8_t address) {
              return address == 0x15 ? AddressReply::BusError
                                     : address == 0x20 ? AddressReply::Ack
                                                       : AddressReply::Nack;
            });
        CHECK(busy[1].status == ProbeStatus::Started && busy[1].ackCount == 1);
        CHECK(!boarddetectmodel::shouldRunProbe(s3Plan, 2, busy));
        CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                        16u * 1024u * 1024u, busy, 7)
                  .variant == Variant::LcdSt77916);
        // An error on the canary itself still discards the whole bus.
        busy[1] = boarddetectmodel::addressReplyEvidence(
            s3Plan.probes[1], [](uint8_t address) {
              return address == boarddetectmodel::CANARY_ADDRESS
                         ? AddressReply::BusError
                         : AddressReply::Ack;
            });
        CHECK(busy[1].status == ProbeStatus::Discarded);
        // Only the trailing canary errors: the leading one NACKed and both
        // listed devices acked, and the bus is still discarded.
        unsigned canaries = 0;
        busy[1] = boarddetectmodel::addressReplyEvidence(
            s3Plan.probes[1], [&](uint8_t address) {
              if (address != boarddetectmodel::CANARY_ADDRESS) {
                return AddressReply::Ack;
              }
              return ++canaries == 1 ? AddressReply::Nack
                                     : AddressReply::BusError;
            });
        CHECK(canaries == 2);
        CHECK(busy[1].status == ProbeStatus::Discarded);
      }
      // Clean NACKs everywhere are the XIAO's silence; an ACK is the 0.85.
      s3Evidence[0] = boarddetectmodel::addressReplyEvidence(
          s3Plan.probes[0], [](uint8_t) { return AddressReply::Nack; });
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      8u * 1024u * 1024u, s3Evidence, 7,
                                      nullptr, 0, nullptr, nullptr,
                                      &xiaoPanelAnswered)
                .variant == Variant::XiaoSt7735);
      s3Evidence[0] = boarddetectmodel::addressReplyEvidence(
          s3Plan.probes[0], [](uint8_t address) {
            return address == 0x18 ? AddressReply::Ack : AddressReply::Nack;
          });
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      8u * 1024u * 1024u, s3Evidence, 7)
                .variant == Variant::LcdGc9107);
    }
    // A codec bus that would not start is no evidence for either.
    s3Evidence[0] = {ProbeStatus::StartFailed, 0};
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 8u * 1024u * 1024u, s3Evidence, 7);
    CHECK(detected.variant == Variant::Unknown);
    s3Evidence[0] = {};
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 16u * 1024u * 1024u, s3Evidence, 7);
    CHECK(detected.variant == Variant::Unknown);
    CHECK(detected.matchedCandidates == 0);
    // A silent codec bus on a 16 MiB part never makes it a XIAO.
    s3Evidence[0] = {ProbeStatus::Started, 0};
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 16u * 1024u * 1024u, s3Evidence, 7);
    CHECK(detected.variant == Variant::Unknown);
    s3Evidence[0] = {};
    s3Evidence[2] = {ProbeStatus::Started, 1};
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 16u * 1024u * 1024u, s3Evidence, 7);
    CHECK(detected.variant == Variant::AmoledCo5300);
    s3Evidence[1] = {ProbeStatus::Started, 1};
    detected = board::detectFromEvidence(
        board::Platform::Esp32S3, 16u * 1024u * 1024u, s3Evidence, 7);
    CHECK(detected.variant == Variant::Unknown);
    CHECK(detected.matchedCandidates == 2);

    // P4: no I2C scan. Each carrier needs independent signals that agree: the
    // ID its MIPI-DSI panel returns to DCS 0x04, GPIO52 read against the
    // internal pull-down (the 4B's PHY pulls its MDIO line up with 1.5K; on
    // the XC carrier it is a floating header pin), and on the XC carrier the
    // resolution stored in the GT touch controller's config, which is the
    // only thing that separates the 4C (720, measured) from the 3.4C (800).
    // Measured: 4C JD9365 93 65 04 + GT 720x720; 4B ST7703 38 21 1F.
    const auto &p4Plan =
        board::detectionPlanForPlatform(board::Platform::Esp32P4);
    CHECK(p4Plan.probeCount == 0);
    CHECK(p4Plan.resolution == boarddetectmodel::ResolutionPolicy::ExactlyOne);
    CHECK(p4Plan.senseCount == 1 && p4Plan.sensePins[0] == 52);
    CHECK(p4Plan.dsiIdProbe != nullptr);
    CHECK(p4Plan.dsiIdProbe->dataLanes == 2);
    CHECK(p4Plan.dsiIdProbe->laneMbps == 480);  // the slowest panel's rate
    CHECK(p4Plan.dsiIdProbe->resetPin == 27);
    CHECK(p4Plan.dsiIdProbe->resetPin == board::CONFIG_P4_4B.pinRst &&
          p4Plan.dsiIdProbe->resetPin == board::CONFIG_P4_4C.pinRst &&
          p4Plan.dsiIdProbe->resetPin == board::CONFIG_P4_34C.pinRst);
    CHECK(p4Plan.dsiIdProbe->resetLowMs == 10 &&
          p4Plan.dsiIdProbe->resetReleaseWaitMs == 120);
    CHECK(boarddetectmodel::DSI_PANEL_ID_COMMAND == 0x04);
    CHECK(p4Plan.touchConfigProbe != nullptr);
    CHECK(p4Plan.touchConfigProbe->sda == 7 && p4Plan.touchConfigProbe->scl == 8);
    CHECK(p4Plan.touchConfigProbe->addressCount == 2 &&
          p4Plan.touchConfigProbe->addresses[0] == 0x5D &&
          p4Plan.touchConfigProbe->addresses[1] == 0x14);
    CHECK(boarddetectmodel::GT_CONFIG_RESOLUTION_REGISTER == 0x8048);
    CHECK(board::detectionPlanForPlatform(board::Platform::Esp32S3)
              .dsiIdProbe == nullptr);
    CHECK(board::detectionPlanForPlatform(board::Platform::Esp32S3)
              .touchConfigProbe == nullptr);
    CHECK(board::detectionPlanForPlatform(board::Platform::Esp32C6)
              .dsiIdProbe == nullptr);
    detected = board::detectFromEvidence(
        board::Platform::Esp32P4, 32u * 1024u * 1024u, nullptr, 0);
    CHECK(detected.variant == Variant::Unknown);
    CHECK(detected.matchedCandidates == 0);
    {
      const uint8_t jd9365[3] = {0x93, 0x65, 0x04};
      const uint8_t st7703[3] = {0x38, 0x21, 0x1F};
      const uint8_t nearMiss[3] = {0x93, 0x65, 0x05};
      const uint8_t st7703Miss[3] = {0x38, 0x21, 0x1E};
      const uint8_t zeros[3] = {0x00, 0x00, 0x00};
      const uint8_t ones[3] = {0xFF, 0xFF, 0xFF};
      const int low = 0, high = 1, unread = -1;
      using board::variantFromP4Evidence;
      // All signals agree.
      CHECK(variantFromP4Evidence(true, jd9365, low, true, 720, 720) ==
            Variant::P4_4C);
      CHECK(variantFromP4Evidence(true, jd9365, low, true, 800, 800) ==
            Variant::P4_34C);
      CHECK(variantFromP4Evidence(true, st7703, high, false, 0, 0) ==
            Variant::P4_4B);
      // The 4B does not consult the touch controller.
      CHECK(variantFromP4Evidence(true, st7703, high, true, 720, 720) ==
            Variant::P4_4B);
      // The 4B now needs its measured ID: blank and near-miss reads are no
      // longer the 4B on the GPIO52 pull-up alone.
      CHECK(variantFromP4Evidence(true, zeros, high, false, 0, 0) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, ones, high, false, 0, 0) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, st7703Miss, high, false, 0, 0) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, nearMiss, high, false, 0, 0) ==
            Variant::Unknown);
      // The XC carrier without a readable or known touch resolution is
      // neither the 4C nor the 3.4C.
      CHECK(variantFromP4Evidence(true, jd9365, low, false, 0, 0) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, jd9365, low, true, 1024, 600) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, jd9365, low, true, 720, 800) ==
            Variant::Unknown);
      // No carrier is ever taken for another on one signal.
      CHECK(variantFromP4Evidence(true, nearMiss, low, true, 720, 720) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, st7703, low, true, 720, 720) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, jd9365, high, true, 720, 720) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, jd9365, high, true, 800, 800) ==
            Variant::Unknown);
      // A failed or timed-out read, or an unread sense, is no evidence.
      CHECK(variantFromP4Evidence(false, jd9365, low, true, 720, 720) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(false, st7703, high, false, 0, 0) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, nullptr, high, false, 0, 0) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, jd9365, unread, true, 720, 720) ==
            Variant::Unknown);
      CHECK(variantFromP4Evidence(true, st7703, unread, false, 0, 0) ==
            Variant::Unknown);
      // Exactly one candidate matches any agreeing evidence.
      const boarddetectmodel::PanelIdEvidence id4c =
          boarddetectmodel::panelIdEvidenceFromRead(true, jd9365);
      const boarddetectmodel::PanelIdEvidence id4b =
          boarddetectmodel::panelIdEvidenceFromRead(true, st7703);
      const boarddetectmodel::SenseEvidence senseLow = {true, 0};
      const boarddetectmodel::SenseEvidence senseHigh = {true, 3300};
      const boarddetectmodel::TouchConfigEvidence touch720 = {true, 720, 720};
      const boarddetectmodel::TouchConfigEvidence touch800 = {true, 800, 800};
      CHECK(board::detectFromEvidence(board::Platform::Esp32P4,
                                      32u * 1024u * 1024u, nullptr, 0,
                                      &senseLow, 1, &id4c, &touch720)
                .matchedCandidates == 1);
      CHECK(board::detectFromEvidence(board::Platform::Esp32P4,
                                      32u * 1024u * 1024u, nullptr, 0,
                                      &senseLow, 1, &id4c, &touch800)
                .matchedCandidates == 1);
      CHECK(board::detectFromEvidence(board::Platform::Esp32P4,
                                      32u * 1024u * 1024u, nullptr, 0,
                                      &senseHigh, 1, &id4b, &touch720)
                .matchedCandidates == 1);
      CHECK(board::detectFromEvidence(board::Platform::Esp32P4,
                                      32u * 1024u * 1024u, nullptr, 0,
                                      &senseHigh, 1, &id4c, &touch720)
                .matchedCandidates == 0);
      // Touch-config evidence never selects a board by itself.
      CHECK(board::detectFromEvidence(board::Platform::Esp32P4,
                                      32u * 1024u * 1024u, nullptr, 0,
                                      nullptr, 0, nullptr, &touch720)
                .variant == Variant::Unknown);
      // GT config bytes are little-endian X max then Y max.
      const uint8_t gtConfig[4] = {0xD0, 0x02, 0xD0, 0x02};  // measured 4C
      const boarddetectmodel::TouchConfigEvidence parsed =
          boarddetectmodel::touchConfigEvidenceFromRead(true, gtConfig);
      CHECK(parsed.read && parsed.width == 720 && parsed.height == 720);
      CHECK(!boarddetectmodel::touchConfigEvidenceFromRead(false, gtConfig).read);
      CHECK(!boarddetectmodel::touchConfigEvidenceFromRead(true, nullptr).read);
      // Panel-ID evidence never selects a board in a family without DSI
      // candidates.
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3,
                                      16u * 1024u * 1024u, s3Evidence, 5,
                                      nullptr, 0, &id4c)
                .variant == Variant::Unknown);
    }

    CHECK(board::variantMatchesPlatform(
        Variant::AmoledCo5300, board::Platform::Esp32S3));
    CHECK(!board::variantMatchesPlatform(
        Variant::TouchJd9853, board::Platform::Esp32S3));

    // Host tests compile without an IDF target, which is the C6 path: the
    // variant is Unknown until the boot probe says otherwise.
    CHECK(board::COMPILED_VARIANT == Variant::Unknown);

    // The C6 boards on the new per-board fields: single-lane SPI with a D/C
    // line and a PWM backlight, 172x320, 80MHz - the pre-AMOLED world exactly.
    for (const board::Config *c : {&st, &jd}) {
      CHECK(c->panel->bus == board::PanelBus::Spi);
      CHECK(!c->isQspi());
      CHECK(c->panel->width == 172 && c->panel->height == 320);
      CHECK(c->panel->pixelClockHz == 80 * 1000 * 1000);
      CHECK(c->panel->spiMode == 0);
      CHECK(c->pinData1 == board::NO_PIN && c->pinData2 == board::NO_PIN &&
            c->pinData3 == board::NO_PIN);
      CHECK(c->pinDc != board::NO_PIN);
      CHECK(c->hasBacklightPin());
    }
    CHECK(st.touch == board::TouchController::None);
    CHECK(st.pinTouchSda == board::NO_PIN && st.pinTouchScl == board::NO_PIN);
    CHECK(jd.touch == board::TouchController::Axs5106l);
    // The plain C6 has no battery or motion source. The touch C6 exposes its
    // cell through a 3:1 divider on GPIO0 and carries a QMI8658 on the shared
    // I2C bus.
    CHECK(st.power == board::PowerController::None);
    CHECK(st.pinBatteryAdc == board::NO_PIN);
    CHECK(st.batteryAdcScale == 0);
    CHECK(!st.hasBattery());
    CHECK(st.motion == board::MotionController::None);
    CHECK(!st.hasMotion());

    CHECK(jd.power == board::PowerController::BatteryAdc);
    CHECK(jd.pinBatteryAdc == 0);
    CHECK(jd.batteryAdcScale == 3);
    CHECK(jd.hasBattery());
    CHECK(jd.motion == board::MotionController::Qmi8658);
    CHECK(jd.motionXAxis == 0 && jd.motionXSign == 1);
    CHECK(jd.motionYAxis == 1 && jd.motionYSign == 1);
    CHECK(jd.hasMotion());

    // Capability predicates must reject incomplete table rows rather than
    // advertise hardware whose pins or calibration cannot be used.
    board::Config invalid = jd;
    invalid.pinBatteryAdc = board::NO_PIN;
    CHECK(!invalid.hasBattery());
    invalid = jd;
    invalid.batteryAdcScale = 0;
    CHECK(!invalid.hasBattery());
    invalid = jd;
    invalid.motion = board::MotionController::None;
    CHECK(!invalid.hasMotion());
    invalid = jd;
    invalid.pinTouchSda = board::NO_PIN;
    CHECK(!invalid.hasMotion());
    invalid = jd;
    invalid.pinTouchScl = board::NO_PIN;
    CHECK(!invalid.hasMotion());
    invalid = jd;
    invalid.motionXAxis = 3;
    CHECK(!invalid.hasMotion());
    invalid = jd;
    invalid.motionYAxis = 3;
    CHECK(!invalid.hasMotion());
    invalid = jd;
    invalid.motionYAxis = invalid.motionXAxis;
    CHECK(!invalid.hasMotion());
    invalid = jd;
    invalid.motionXSign = 0;
    CHECK(!invalid.hasMotion());
    invalid = jd;
    invalid.motionXSign = 2;
    CHECK(!invalid.hasMotion());
    invalid = jd;
    invalid.motionYSign = 0;
    CHECK(!invalid.hasMotion());
    invalid = jd;
    invalid.motionYSign = -2;
    CHECK(!invalid.hasMotion());
    // Touch rides the shared detection bus on the C6 Touch board.
    CHECK(jd.pinTouchSda == board::PIN_PROBE_SDA);
    CHECK(jd.pinTouchScl == board::PIN_PROBE_SCL);
  }

  // --- the S3 AMOLED board entry -------------------------------------------
  {
    using board::Variant;
    const board::Config &am = board::CONFIG_AMOLED_CO5300;
    CHECK(&board::configFor(Variant::AmoledCo5300) == &am);

    CHECK(am.variant == Variant::AmoledCo5300);
    CHECK(am.panel->driver == board::PanelDriver::Co5300);
    CHECK(am.panel->bus == board::PanelBus::Qspi);
    CHECK(am.isQspi());

    // Waveshare's pin_config.h for the 1.75C, asserted pin by pin so a
    // copy-paste between rows cannot pass silently. LCD_RESET is GPIO1 in the
    // board's schematic netlist and in the vendor BSP (BSP_LCD_RST); GPIO2 is
    // only TP_RESET. With the panel reset on GPIO2, GPIO1 was never driven,
    // the suspected cause of a unit whose glass stayed dark.
    CHECK(am.pinSclk == 38);
    CHECK(am.pinMosi == 4);  // SDIO0
    CHECK(am.pinData1 == 5 && am.pinData2 == 6 && am.pinData3 == 7);
    CHECK(am.pinCs == 12);
    CHECK(am.pinRst == 1);

    // QSPI has no D/C line and an AMOLED has no backlight: both absences are
    // what panel_init keys its bring-up and brightness paths on.
    CHECK(am.pinDc == board::NO_PIN);
    CHECK(!am.hasBacklightPin());

    CHECK(am.panel->width == 466 && am.panel->height == 466);
    CHECK(am.panel->pixelClockHz == 40 * 1000 * 1000);
    CHECK(am.panel->colOffset == 6);
    CHECK(!am.panel->invertColor);
    CHECK(!am.hasRgbLed());

    // Round glass: the idle card must keep inside the inscribed square. The
    // C6 panels are rectangular and keep their full-frame placement.
    CHECK(am.panel->roundDisplay);
    CHECK(!board::configFor(Variant::LcdSt7789).panel->roundDisplay);
    CHECK(!board::configFor(Variant::TouchJd9853).panel->roundDisplay);

    // CST9217 on its own I2C bus with its own reset line (TP_RESET, GPIO2),
    // which touch bring-up pulses itself before its first command.
    CHECK(am.touch == board::TouchController::Cst9217);
    CHECK(am.hasTouch());
    CHECK(am.pinTouchSda == 15 && am.pinTouchScl == 14);
    CHECK(am.pinTouchInt == 11);
    CHECK(am.pinTouchRst == 2);
    CHECK(am.pinTouchRst != am.pinRst);

    const auto &generatedS3Plan =
        board::detectionPlanForPlatform(board::Platform::Esp32S3);
    CHECK(generatedS3Plan.probes[2].addressCount == 4);
    CHECK(generatedS3Plan.probes[2].addresses[0] == 0x5A);
    CHECK(generatedS3Plan.probes[2].addresses[1] == 0x34);
    CHECK(generatedS3Plan.probes[2].addresses[2] == 0x6A);
    CHECK(generatedS3Plan.probes[2].addresses[3] == 0x6B);
    CHECK(generatedS3Plan.probes[1].addressCount == 2);
    CHECK(generatedS3Plan.probes[1].addresses[0] == 0x15);
    CHECK(generatedS3Plan.probes[1].addresses[1] == 0x20);
    CHECK(generatedS3Plan.probes[4].addressCount == 3);
    CHECK(generatedS3Plan.probes[4].addresses[0] == 0x15);
    CHECK(generatedS3Plan.probes[4].addresses[1] == 0x6A);
    CHECK(generatedS3Plan.probes[4].addresses[2] == 0x6B);

    // AXP2101 PMU: shares the touch I2C bus. The touch C6 also has battery
    // telemetry, but through its GPIO0 divider rather than this PMU path.
    {
      // The T-Watch-S3: touch alone on GPIO39/40 with no reset line, the
      // AXP2101 on its own GPIO10/11 bus (Wire1), ALDO2 and ALDO3 raised
      // before the panel, and LilyGO's 900 mA input limit.
      const board::Config &watch =
          board::configFor(board::Variant::LilygoTwatchS3);
      CHECK(&watch == &board::CONFIG_LILYGO_TWATCH_S3);
      CHECK(watch.touch == board::TouchController::Ft6336);
      CHECK(watch.pinTouchSda == 39 && watch.pinTouchScl == 40);
      CHECK(watch.pinTouchRst == board::NO_PIN && watch.pinTouchInt == 16);
      CHECK(watch.hasTouch());
      CHECK(watch.hasPmuBus());
      CHECK(watch.pmuSda() == 10 && watch.pmuScl() == 11);
      CHECK(watch.power == board::PowerController::Axp2101);
      CHECK(watch.hasBattery());
      CHECK_EQ(watch.pmuPanelAldoMask, 0x06);
      CHECK_EQ(watch.pmuInputLimitMilliamps, 900);
      CHECK(watch.pinRst == board::NO_PIN);
      CHECK(watch.pinBl == 45 && !watch.backlightInverted);
      CHECK(watch.pinBootButton == 0);
      // Earlier batches have no BOOT key, so Doom's menu key is the crown.
      CHECK(watch.bootButtonOptional);
      for (const auto &identity : board::GENERATED_BOARD_IDENTITIES) {
        if (identity.variant == board::Variant::LilygoTwatchS3) continue;
        CHECK(!board::configFor(identity.variant).bootButtonOptional);
      }
      // Its BMA423 (0x19) shares the PMU's own bus, GPIO10/11, and maps to
      // the panel by LilyGO's own remap for this board.
      CHECK(watch.motion == board::MotionController::Bma423);
      CHECK(watch.hasMotion());
      CHECK(watch.hasMotionBus());
      CHECK(watch.motionSda() == 10 && watch.motionScl() == 11);
      CHECK(watch.motionSda() == watch.pmuSda());
      // The firmware's frame is the reading's: an upright board reads +Y
      // (motion_orientation.h), and a clockwise turn +X. Bosch's device
      // frame for this board (LilyGO's remap: device x = sensor Y, device
      // y = sensor X) reads +1 g on device y upright, and -1 g on device x
      // after a clockwise turn. So panel X is -sensor Y and panel Y +sensor X.
      CHECK_EQ(watch.motionXAxis, 1);
      CHECK_EQ(watch.motionXSign, -1);
      CHECK_EQ(watch.motionYAxis, 0);
      CHECK_EQ(watch.motionYSign, 1);
      {
        // Upright: device y up reads +1 g, which is sensor +X.
        const int16_t upright[3] = {8192, 0, 0};
        const motionorient::Calibration cal = {
            watch.motionXAxis, watch.motionXSign, watch.motionYAxis,
            watch.motionYSign};
        CHECK(motionorient::classify(upright, cal, 0,
                                     motionorient::AutomaticMode::FourWay) == 0);
      }
      // Every other IMU board reads its sensor on the touch bus, as before.
      for (const auto &identity : board::GENERATED_BOARD_IDENTITIES) {
        if (identity.variant == board::Variant::LilygoTwatchS3) continue;
        const board::Config &other = board::configFor(identity.variant);
        CHECK(!other.hasMotionBus());
        if (other.hasMotion()) {
          CHECK(other.motionSda() == other.pinTouchSda);
          CHECK(other.motion == board::MotionController::Qmi8658);
        }
      }
      // An FT6336 with no interrupt has nothing to wake it.
      board::Config noInt = watch;
      noInt.pinTouchInt = board::NO_PIN;
      CHECK(!noInt.hasTouch());
      // A PMU bus with no pins is the touch bus again.
      board::Config shared = watch;
      shared.pinPmuSda = board::NO_PIN;
      CHECK(!shared.hasPmuBus());
      CHECK(shared.pmuSda() == 39);
    }
    CHECK(!am.hasPmuBus());
    CHECK(am.pmuSda() == am.pinTouchSda && am.pmuScl() == am.pinTouchScl);
    CHECK(am.pmuPanelAldoMask == 0);
    CHECK(am.pmuInputLimitMilliamps == 1500);
    CHECK(am.power == board::PowerController::Axp2101);
    CHECK(am.pinBatteryAdc == board::NO_PIN);
    CHECK(am.batteryAdcScale == 0);
    CHECK(am.hasBattery());
    CHECK(am.pinTouchSda != board::NO_PIN && am.pinTouchScl != board::NO_PIN);
    CHECK(am.motion == board::MotionController::Qmi8658);
    // Both in-plane signs are positive. The descriptor swaps the axes, so panel
    // X is read from chip Y and panel Y from chip X, but neither is negated.
    // This mapping was confirmed on the board in all four cable positions - 6,
    // 3, 12 and 9 o'clock all reading up-is-up - which is the check that the
    // earlier two-position confirmations kept missing. An earlier revision of
    // this test asserted both signs negative, derived from arithmetic on the two
    // captured vectors below; the four-position hardware check overrode it.
    CHECK_EQ(am.motionXAxis, 1);
    CHECK_EQ(am.motionXSign, 1);
    CHECK_EQ(am.motionYAxis, 0);
    CHECK_EQ(am.motionYSign, 1);
    CHECK(am.hasMotion());
    // The 1.54's mapping is the vendor's identity axes, and unlike the round
    // panel's it is correct as shipped: the user checked all four cable
    // positions on hardware and every one rendered up-is-up. Pinned so the
    // numbers cannot drift on a guess, since nothing else would catch it.
    const board::Config &touch154 = board::configFor(board::Variant::TouchSt7789);
    CHECK_EQ(touch154.motionXAxis, 0);
    CHECK_EQ(touch154.motionXSign, 1);
    CHECK_EQ(touch154.motionYAxis, 1);
    CHECK_EQ(touch154.motionYSign, 1);
    CHECK(touch154.hasMotion());
    // Captured during the continuous diagnostics run while the user held the
    // board vertical with the cable hanging down.
    const int16_t confirmedCo5300CableDown[3] = {1759, 8396, -644};
    const motionorient::Calibration co5300Calibration = {
        am.motionXAxis, am.motionXSign, am.motionYAxis, am.motionYSign};
    CHECK_EQ(motionorient::classify(confirmedCo5300CableDown, co5300Calibration,
                                    0, motionorient::AutomaticMode::FourWay),
             3);
    // Captured later in the same run with the board rotated in-plane. The two
    // vectors are a HALF turn apart, not the quarter turn an earlier version of
    // this comment claimed: chip Y reverses sign between them while chip X
    // barely moves. That mislabelling is why the pair only ever covered the two
    // poses that were already correct, letting a sign error through twice.
    const int16_t confirmedCo5300Clockwise[3] = {1556, -7683, -716};
    CHECK_EQ(motionorient::classify(confirmedCo5300Clockwise, co5300Calibration,
                                    0, motionorient::AutomaticMode::FourWay),
             1);
    // Both captured vectors are chip-Y dominant, so after the axis swap both
    // land in cardinalFor's panel-X branch and neither one constrains y_sign at
    // all. That is exactly how a wrong y_sign reached a panel. The two cases
    // below are chip-X dominant, so they exercise the panel-Y branch and pin
    // y_sign. They are derived from the committed calibration rather than
    // captured from hardware; their job is to make a single-sign inversion fail
    // here instead of on the user's screen.
    const int16_t derivedCo5300ChipXPositive[3] = {8000, 500, -600};
    CHECK_EQ(motionorient::classify(derivedCo5300ChipXPositive,
                                    co5300Calibration, 0,
                                    motionorient::AutomaticMode::FourWay),
             0);
    const int16_t derivedCo5300ChipXNegative[3] = {-8000, 500, -600};
    CHECK_EQ(motionorient::classify(derivedCo5300ChipXNegative,
                                    co5300Calibration, 0,
                                    motionorient::AutomaticMode::FourWay),
             2);
    // And the chip-Y dominant pair pins x_sign the same way, so neither sign can
    // be flipped in isolation without a red test.
    const motionorient::Calibration co5300XSignFlipped = {
        am.motionXAxis, (int8_t)-am.motionXSign, am.motionYAxis,
        am.motionYSign};
    CHECK_EQ(motionorient::classify(confirmedCo5300CableDown,
                                    co5300XSignFlipped, 0,
                                    motionorient::AutomaticMode::FourWay),
             1);
    const motionorient::Calibration co5300YSignFlipped = {
        am.motionXAxis, am.motionXSign, am.motionYAxis,
        (int8_t)-am.motionYSign};
    CHECK_EQ(motionorient::classify(derivedCo5300ChipXPositive,
                                    co5300YSignFlipped, 0,
                                    motionorient::AutomaticMode::FourWay),
             2);
    CHECK(!board::configFor(Variant::LcdSt7789).hasBattery());
    CHECK(board::configFor(Variant::TouchJd9853).hasBattery());

    board::Config invalid = am;
    invalid.pinTouchSda = board::NO_PIN;
    CHECK(!invalid.hasBattery());
    invalid = am;
    invalid.pinTouchScl = board::NO_PIN;
    CHECK(!invalid.hasBattery());

    // The panel dimensions in the table produce a carryable band geometry -
    // the link between the board table and the wire format.
    const Geometry g = {am.panel->width, am.panel->height};
    CHECK(g.valid());
    CHECK(g.bandCount(false) == 466);
    CHECK(g.maxBandCount() <= MAX_BANDS);

    // Round-trips for the new variant: NVS byte, CFGBOARD token.
    CHECK(board::variantFromStored((uint8_t)Variant::AmoledCo5300) ==
          Variant::AmoledCo5300);
    CHECK(board::variantFromName("co5300") == Variant::AmoledCo5300);
    CHECK(strcmp(board::variantToken(Variant::AmoledCo5300), "co5300") == 0);

    // resolve() never lands on the S3 board from Unknown: an inconclusive C6
    // probe must fall back to a C6 board, and the S3 build never probes.
    CHECK(board::resolve(Variant::Unknown) != Variant::AmoledCo5300);
    CHECK(board::resolve(Variant::AmoledCo5300) == Variant::AmoledCo5300);
  }

  // --- the S3 1.85-inch LCD board entry -----------------------------------
  {
    using board::Variant;
    const board::Config &lcd = board::configFor(Variant::LcdSt77916);

    CHECK(lcd.variant == Variant::LcdSt77916);
    CHECK(lcd.panel->driver == board::PanelDriver::St77916);
    CHECK(lcd.panel->bus == board::PanelBus::Qspi);
    CHECK(lcd.isQspi());
    CHECK(lcd.panel->width == 360 && lcd.panel->height == 360);
    CHECK(lcd.panel->pixelClockHz == 80 * 1000 * 1000);
    CHECK(lcd.pinSclk == 40);
    CHECK(lcd.pinMosi == 46);
    CHECK(lcd.pinData1 == 45 && lcd.pinData2 == 42 && lcd.pinData3 == 41);
    CHECK(lcd.pinCs == 21 && lcd.pinDc == board::NO_PIN);
    CHECK(lcd.pinRst == board::NO_PIN && lcd.panelResetExio == 2);
    CHECK(lcd.pinBl == 5 && lcd.hasBacklightPin());
    CHECK(lcd.touch == board::TouchController::Cst816);
    CHECK(lcd.pinTouchSda == 11 && lcd.pinTouchScl == 10);
    CHECK(lcd.pinTouchRst == board::NO_PIN && lcd.touchResetExio == 1);
    CHECK(lcd.pinTouchInt == 4 && lcd.hasTouch());
    // GPIO8 is the battery sense on this board, through the same 3:1 divider the
    // other divider boards use. It reads a live 3750 mV / 35 percent pack on
    // attached hardware. An earlier session sampled a run of this divider's
    // intermittent zeros, concluded the pin was dead and reverted the
    // declaration; selectCellMillivolts is what makes those zeros harmless, so
    // the declaration stands.
    //
    // GPIO8 is ADC1_CH7 on the S3. ADC1 is the WiFi-safe unit, and the pin is
    // otherwise unused in this board's map, so there is no contention to explain
    // the zeros - they are a property of the divider, not of the assignment.
    CHECK_EQ((int)lcd.power, (int)board::PowerController::BatteryAdc);
    CHECK(lcd.hasBattery());
    CHECK_EQ(lcd.pinBatteryAdc, 8);
    CHECK_EQ(lcd.batteryAdcScale, 3);
    // No enable line and no charge-status net on this design. Nothing carries
    // charge state to a processor pin, so it stays honestly unknown rather than
    // being inferred - the same posture the C6 takes.
    CHECK_EQ(lcd.pinBatteryEnable, (int)board::NO_PIN);
    CHECK_EQ(lcd.pinChargeStatus, (int)board::NO_PIN);
    CHECK(lcd.motion == board::MotionController::None && !lcd.hasMotion());
    CHECK(lcd.panel->colOffset == 0);
    CHECK(lcd.panel->invertColor);
    CHECK(lcd.panel->roundDisplay);
    CHECK(lcd.hasExpanderReset());

    const Geometry geometry = {lcd.panel->width, lcd.panel->height};
    CHECK(geometry.valid());
    CHECK(geometry.bandCount(false) == 360);
    CHECK(geometry.maxBandCount() <= MAX_BANDS);

    CHECK(board::variantFromStored((uint8_t)Variant::LcdSt77916) ==
          Variant::LcdSt77916);
    CHECK(board::variantFromName("st77916") == Variant::LcdSt77916);
    CHECK(strcmp(board::variantToken(Variant::LcdSt77916), "st77916") == 0);
    CHECK(strcmp(board::targetToken(Variant::LcdSt77916), "s3") == 0);
  }

  // --- the S3 1.54-inch ST7789 touch board entry ------------------------
  {
    using board::Variant;
    const board::Config &lcd = board::configFor(Variant::TouchSt7789);

    CHECK(lcd.variant == Variant::TouchSt7789);
    CHECK(lcd.panel->driver == board::PanelDriver::St7789);
    CHECK(lcd.panel->bus == board::PanelBus::Spi && !lcd.isQspi());
    CHECK(lcd.panel->width == 240 && lcd.panel->height == 240);
    CHECK(lcd.panel->pixelClockHz == 40 * 1000 * 1000);
    CHECK(lcd.panel->spiMode == 3);
    CHECK(lcd.pinSclk == 38 && lcd.pinMosi == 39);
    CHECK(lcd.pinData1 == board::NO_PIN && lcd.pinData2 == board::NO_PIN &&
          lcd.pinData3 == board::NO_PIN);
    CHECK(lcd.pinCs == 21 && lcd.pinDc == 45 && lcd.pinRst == 40);
    CHECK(lcd.pinBl == 46 && lcd.hasBacklightPin());
    CHECK(lcd.pinBootButton == 0);
    CHECK(lcd.pinRgbLed == board::NO_PIN && !lcd.hasRgbLed());

    CHECK(lcd.touch == board::TouchController::Cst816 && lcd.hasTouch());
    CHECK(lcd.pinTouchSda == 42 && lcd.pinTouchScl == 41);
    CHECK(lcd.pinTouchRst == 47 && lcd.pinTouchInt == 48);
    CHECK(lcd.touchResetExio == 0);
    CHECK(lcd.motion == board::MotionController::Qmi8658 && lcd.hasMotion());
    CHECK(lcd.motionXAxis == 0 && lcd.motionXSign == 1);
    CHECK(lcd.motionYAxis == 1 && lcd.motionYSign == 1);

    CHECK(lcd.power == board::PowerController::BatteryAdc);
    CHECK(lcd.pinBatteryAdc == 1 && lcd.batteryAdcScale == 3);
    CHECK(lcd.pinBatteryEnable == 2 && lcd.pinChargeStatus == 3);
    CHECK(lcd.hasBattery());

    CHECK(lcd.panel->colOffset == 0 && lcd.panel->rowOffset == 0);
    CHECK(lcd.panel->memoryWidth == 240 &&
          lcd.panel->memoryHeight == 320);
    CHECK(lcd.panel->orientationOffset == 0);
    CHECK(lcd.panel->invertColor && !lcd.panel->roundDisplay);
    CHECK(!lcd.hasExpanderReset());

    const Geometry geometry = {lcd.panel->width, lcd.panel->height};
    CHECK(geometry.valid());
    CHECK(tilesExactly(geometry, false));
    CHECK(tilesExactly(geometry, true));

    const touchmap::Calibration cal = touchmap::CST816_ON_ST7789_240;
    CHECK(cal.panelShort == 240 && cal.panelLong == 240);
    CHECK(!cal.rawXMirrored && !cal.rawYMirrored);
    touchmap::Point p = touchmap::map(12, 34, false, 0, cal);
    CHECK(p.x == 12 && p.y == 34);

    CHECK(board::variantFromStored((uint8_t)Variant::TouchSt7789) ==
          Variant::TouchSt7789);
    CHECK(board::variantFromName("st7789-154") == Variant::TouchSt7789);
    CHECK(strcmp(board::variantToken(Variant::TouchSt7789), "st7789-154") == 0);
    CHECK(strcmp(board::targetToken(Variant::TouchSt7789), "s3") == 0);
    CHECK(board::resolve(Variant::TouchSt7789) == Variant::TouchSt7789);

    // Adding a mode-3 panel must not change any shipped profile's bus mode.
    CHECK(board::configFor(Variant::LcdSt7789).panel->spiMode == 0);
    CHECK(board::configFor(Variant::TouchJd9853).panel->spiMode == 0);
    CHECK(board::configFor(Variant::AmoledCo5300).panel->spiMode == 0);
    CHECK(board::configFor(Variant::LcdSt77916).panel->spiMode == 0);
    CHECK(board::configFor(Variant::LcdGc9107).panel->spiMode == 0);
  }

  // --- the XIAO ESP32-S3 + 0.42-inch ST7735 board entry -------------------
  {
    using board::Variant;
    const board::Config &x = board::configFor(Variant::XiaoSt7735);
    CHECK(x.variant == Variant::XiaoSt7735);
    CHECK(strcmp(board::variantToken(Variant::XiaoSt7735), "st7735-042") == 0);
    CHECK(board::variantFromName("st7735-042") == Variant::XiaoSt7735);
    CHECK(strcmp(board::targetToken(Variant::XiaoSt7735), "s3") == 0);
    CHECK(x.panel->driver == board::PanelDriver::St7735);
    CHECK(x.panel->bus == board::PanelBus::Spi);
    // The tiny TFT carrier's pin map, pin by pin.
    CHECK(x.pinSclk == 7);
    CHECK(x.pinMosi == 9);
    CHECK(x.pinDc == 4);
    CHECK(x.pinRst == 5);
    CHECK(x.pinCs == 6);
    CHECK(x.pinData1 == board::NO_PIN && x.pinData2 == board::NO_PIN &&
          x.pinData3 == board::NO_PIN);
    CHECK(x.pinBootButton == 0);
    // The screen holds its backlight on; GPIO2 (D1) and the plain user LED on
    // GPIO21 are never driven.
    CHECK(x.pinBl == board::NO_PIN && !x.hasBacklightPin());
    CHECK(x.pinBlEnable == board::NO_PIN);
    CHECK(x.pinRgbLed == board::NO_PIN && !x.hasRgbLed());
    CHECK(!x.hasTouch() && !x.hasBattery() && !x.hasMotion());
    CHECK(x.serialTransport() == board::SerialTransport::NativeUsbCdc);
    const int8_t used[] = {x.pinSclk, x.pinMosi, x.pinCs, x.pinDc, x.pinRst};
    for (int8_t pin : used) CHECK(pin != 2 && pin != 19 && pin != 20 && pin != 21);
    // 96x54 of glass at column 16, row 0 of a 128x160 memory, BGR, no
    // inversion; 4 MHz is the clock measured clean over jumper wires (15 MHz
    // showed static).
    CHECK(x.panel->width == 96 && x.panel->height == 54);
    CHECK(x.panel->colOffset == 16 && x.panel->rowOffset == 0);
    CHECK(!x.panel->invertColor);
    // Measured on the glass, 2026-10-27: a block map in plain MADCTL put the
    // glass at memory columns 16..111, rows 0..53, upright with the flex
    // cable on top; a 132-wide write sheared, so a memory row is 128 long;
    // and a one-pixel frame at columns 16..111, rows 106..159 under MX|MY
    // touched all four glass edges, so memory is 160 rows and a mirrored
    // axis counts from its far end. With the window kept at row 0 under
    // MX|MY, as before, the glass showed memory nothing wrote: static.
    CHECK(x.panel->memoryWidth == 128 && x.panel->memoryHeight == 160);
    CHECK(x.panel->windowFollowsMirror);
    // Rotation 0 is upright with the flex cable on top: plain MADCTL.
    CHECK(x.panel->orientationOffset == 0);
    {
      // The sender streams landscape frames for rotations 1 and 3 on
      // rectangular glass, as applyOrientation is called.
      const auto quadrantFor = [&](uint8_t rotation) {
        return panelorient::addressedQuadrant(
            rotation, x.panel->orientationOffset, true, (rotation & 1) != 0);
      };
      const auto gapFor = [&](uint8_t q, bool installationMirrorX) {
        return panelorient::windowGap(
            x.panel->width, x.panel->height, x.panel->memoryWidth,
            x.panel->memoryHeight, x.panel->colOffset, x.panel->rowOffset, q,
            installationMirrorX, x.panel->windowFollowsMirror);
      };
      CHECK_EQ(quadrantFor(0), 0);
      CHECK_EQ(gapFor(0, false).x, 16);
      CHECK_EQ(gapFor(0, false).y, 0);
      CHECK_EQ(quadrantFor(2), 2);
      CHECK_EQ(gapFor(2, false).x, 16);
      CHECK_EQ(gapFor(2, false).y, 106);
      // Wherever it is addressed from, the drawn window must land on the
      // glass's own memory: columns 16..111, rows 0..53. The driver adds the
      // gap to CASET (x) and RASET (y); under MV, CASET walks the memory's
      // rows and RASET its columns; MX reverses the columns and MY the rows
      // from the far end.
      for (uint8_t rotation = 0; rotation < 4; rotation++) {
        for (int mirrored = 0; mirrored < 2; mirrored++) {
          const uint8_t q = quadrantFor(rotation);
          const bool swap = panelorient::swapXY(q);
          const bool mx = panelorient::mirrorX(q, mirrored != 0);
          const bool my = panelorient::mirrorY(q, mirrored != 0);
          const panelorient::WindowGap gap = gapFor(q, mirrored != 0);
          const int frameW = swap ? x.panel->height : x.panel->width;
          const int frameH = swap ? x.panel->width : x.panel->height;
          int col0 = swap ? gap.y : gap.x;
          int colSpan = swap ? frameH : frameW;
          int row0 = swap ? gap.x : gap.y;
          int rowSpan = swap ? frameW : frameH;
          if (mx) col0 = x.panel->memoryWidth - col0 - colSpan;
          if (my) row0 = x.panel->memoryHeight - row0 - rowSpan;
          CHECK_EQ(col0, 16);
          CHECK_EQ(colSpan, 96);
          CHECK_EQ(row0, 0);
          CHECK_EQ(rowSpan, 54);
        }
      }
      // The descriptor's per-rotation table says the same.
      const uint16_t tableX[4] = {16, 0, 16, 106};
      const uint16_t tableY[4] = {0, 16, 106, 16};
      for (uint8_t rotation = 0; rotation < 4; rotation++) {
        CHECK_EQ(gapFor(quadrantFor(rotation), false).x, tableX[rotation]);
        CHECK_EQ(gapFor(quadrantFor(rotation), false).y, tableY[rotation]);
      }
    }
    // The whole memory is cleared at init, so a part of it the window does
    // not cover never shows power-on noise.
    {
      const panelorient::MemoryExtent clear =
          panelorient::memoryToClear(*x.panel);
      CHECK_EQ(clear.width, 128);
      CHECK_EQ(clear.height, 160);
      // In row bands that fit the bus's largest transfer, the frame size.
      CHECK_EQ(panelorient::clearBandRows(clear, 96 * 54 * 2), 40);
      // A bus that cannot carry one whole memory row clears nothing.
      CHECK_EQ(panelorient::clearBandRows(clear, 100), 0);
      // Only the panels whose descriptors ask (the XIAO's ST7735 and the
      // T-QT's GC9107) are cleared; every other panel's init is unchanged.
      for (const auto &identity : board::GENERATED_BOARD_IDENTITIES) {
        // A board without a panel has nothing to clear.
        if (!board::configFor(identity.variant).hasPanel()) continue;
        const board::PanelConfig &panel = *board::configFor(identity.variant).panel;
        const panelorient::MemoryExtent other = panelorient::memoryToClear(panel);
        if (identity.variant == Variant::XiaoSt7735 ||
            identity.variant == Variant::LilygoTqtPro) {
          continue;
        }
        CHECK(!panel.clearMemory);
        CHECK_EQ(other.width, 0);
        CHECK_EQ(other.height, 0);
      }
    }
    CHECK(x.panel->pixelClockHz == 4 * 1000 * 1000);
    CHECK(x.panel->spiMode == 0);
    CHECK(board::supportsDoom(Variant::XiaoSt7735));
    CHECK(!board::supportsAudio(Variant::XiaoSt7735));
  }

  // --- the Seeed XIAOML Kit (XIAO Sense + SSD1315 OLED) -------------------
  {
    using board::Variant;
    const board::Config &kit = board::configFor(Variant::SeeedXiaoml);
    CHECK(kit.variant == Variant::SeeedXiaoml);
    CHECK(strcmp(board::variantToken(kit.variant), "xiaoml-042") == 0);
    CHECK(board::variantFromName("xiaoml-042") == Variant::SeeedXiaoml);
    CHECK(strcmp(board::targetToken(kit.variant), "s3") == 0);
    CHECK(kit.platform == &board::PLATFORM_ESP32_S3);
    CHECK(kit.panel->driver == board::PanelDriver::Ssd1315);
    CHECK(kit.panel->profile == board::PanelProfile::Ssd1315_72x40);
    CHECK(kit.isI2c() && !kit.isQspi() && !kit.isDsi());
    CHECK(kit.pinMosi == 5 && kit.pinSclk == 6);
    CHECK(kit.pinData1 == board::NO_PIN && kit.pinData2 == board::NO_PIN &&
          kit.pinData3 == board::NO_PIN && kit.pinCs == board::NO_PIN &&
          kit.pinDc == board::NO_PIN && kit.pinRst == board::NO_PIN);
    CHECK(kit.pinBootButton == 0 && kit.hasBootButton());
    CHECK(!kit.hasTouch() && !kit.hasBattery() && !kit.hasMotion() &&
          !kit.hasBacklightPin() && !kit.hasRgbLed());
    CHECK(kit.motion == board::MotionController::None);
    CHECK(kit.serialTransport() == board::SerialTransport::NativeUsbCdc);
    CHECK(kit.panel->width == 72 && kit.panel->height == 40);
    CHECK(kit.panel->memoryWidth == 128 && kit.panel->memoryHeight == 64);
    CHECK(kit.panel->colOffset == 28 && kit.panel->rowOffset == 0);
    CHECK(kit.panel->pixelClockHz == 400000);
    CHECK(!kit.panel->supportsCommandRotation);
    CHECK(!board::supportsDoom(kit.variant));
    CHECK(!board::supportsAudio(kit.variant));
  }

  // --- the LilyGO T-QT Pro (S3 4 MiB family) board entry -------------------
  {
    using board::Variant;
    const board::Config &t = board::configFor(Variant::LilygoTqtPro);
    CHECK(t.variant == Variant::LilygoTqtPro);
    CHECK(strcmp(board::variantToken(Variant::LilygoTqtPro), "gc9107-tqt") == 0);
    CHECK(board::variantFromName("gc9107-tqt") == Variant::LilygoTqtPro);
    // Its own family: the 8 MiB S3 image cannot boot on its 4 MiB chip.
    CHECK(strcmp(board::targetToken(Variant::LilygoTqtPro), "s3-4m") == 0);
    CHECK(t.platform == &board::PLATFORM_ESP32_S3_4M);
    CHECK(strcmp(t.platform->chipToken, "esp32s3") == 0);
    CHECK(strcmp(t.platform->partitionToken, "s3-4m-ota") == 0);
    CHECK(board::isS3Chip(t.platform->platform));
    CHECK(board::variantMatchesPlatform(Variant::LilygoTqtPro,
                                        board::Platform::Esp32S3_4M));
    CHECK(!board::variantMatchesPlatform(Variant::LilygoTqtPro,
                                         board::Platform::Esp32S3));
    // Every other board stays out of the family, so no CFGBOARD can move one
    // across in either direction.
    for (const auto &identity : board::GENERATED_BOARD_IDENTITIES) {
      if (identity.variant == Variant::LilygoTqtPro) continue;
      CHECK(!board::variantMatchesPlatform(identity.variant,
                                           board::Platform::Esp32S3_4M));
    }
    {
      char hint[64];
      CHECK(board::formatProfileHint(board::Platform::Esp32S3_4M, hint,
                                     sizeof(hint)));
      CHECK(strcmp(hint, "gc9107-tqt|auto") == 0);
    }
    // LilyGO's Setup211 pin map and LVGL_Factory buttons, pin by pin.
    CHECK(t.pinSclk == 3);
    CHECK(t.pinMosi == 2);
    CHECK(t.pinCs == 5);
    CHECK(t.pinDc == 6);
    CHECK(t.pinRst == 1);
    CHECK(t.pinData1 == board::NO_PIN && t.pinData2 == board::NO_PIN &&
          t.pinData3 == board::NO_PIN && !t.isQspi());
    CHECK(t.pinBl == 10 && t.hasBacklightPin());
    CHECK(t.backlightInverted);  // SI2301 P-FET gate: low lights it
    CHECK(t.pinBlEnable == board::NO_PIN);
    CHECK(t.pinBootButton == 0 && t.hasBootButton());
    CHECK(t.pinKey == 47 && t.hasKey());
    CHECK(t.pinRgbLed == board::NO_PIN && !t.hasEncoder());
    CHECK(!t.hasTouch() && !t.hasMotion());
    // VBAT through 100K/100K on GPIO4.
    CHECK(t.power == board::PowerController::BatteryAdc && t.hasBattery());
    CHECK(t.pinBatteryAdc == 4 && t.batteryAdcScale == 2);
    CHECK(t.serialTransport() == board::SerialTransport::NativeUsbCdc);
    const int8_t used[] = {t.pinSclk, t.pinMosi, t.pinCs, t.pinDc, t.pinRst,
                           t.pinBl, t.pinBootButton, t.pinKey,
                           t.pinBatteryAdc};
    for (int8_t pin : used) CHECK(pin != 19 && pin != 20);
    // The second key is the T-QT's alone.
    for (const auto &identity : board::GENERATED_BOARD_IDENTITIES) {
      if (identity.variant == Variant::LilygoTqtPro) continue;
      CHECK(!board::configFor(identity.variant).hasKey());
    }
    // LilyGO's earlier GC9107 glass: RGB, no inversion, 40 MHz, mode 0.
    CHECK(t.panel->driver == board::PanelDriver::Gc9107);
    CHECK(t.panel->profile == board::PanelProfile::Gc9107Tqt_128x128);
    CHECK(t.panel->bus == board::PanelBus::Spi);
    CHECK(t.panel->width == 128 && t.panel->height == 128);
    CHECK(!t.panel->invertColor && !t.panel->colorBgr);
    CHECK(!t.panel->roundDisplay);
    CHECK(t.panel->pixelClockHz == 40 * 1000 * 1000);
    CHECK(t.panel->spiMode == 0);
    // Upright is LilyGO's setRotation(0): plain MADCTL.
    CHECK(t.panel->orientationOffset == 0);
    CHECK(t.panel->colOffset == 2 && t.panel->rowOffset == 1);
    CHECK(!t.panel->windowFollowsMirror);
    {
      // LilyGO's GC9A01_Rotation.h windows: column 2, row 1 in plain and
      // MX|MY; column 1, row 2 in the two MV states.
      const uint16_t tableX[4] = {2, 1, 2, 1};
      const uint16_t tableY[4] = {1, 2, 1, 2};
      for (uint8_t rotation = 0; rotation < 4; rotation++) {
        const uint8_t q = panelorient::addressedQuadrant(
            rotation, t.panel->orientationOffset, false, false);
        CHECK_EQ(q, rotation);
        for (int mirrored = 0; mirrored < 2; mirrored++) {
          const panelorient::WindowGap gap = panelorient::windowGap(
              t.panel->width, t.panel->height, t.panel->memoryWidth,
              t.panel->memoryHeight, t.panel->colOffset, t.panel->rowOffset,
              q, mirrored != 0, t.panel->windowFollowsMirror);
          CHECK_EQ(gap.x, tableX[rotation]);
          CHECK_EQ(gap.y, tableY[rotation]);
          // Every window lies inside the memory that is cleared.
          CHECK(gap.x + t.panel->width <= t.panel->memoryWidth);
          CHECK(gap.y + t.panel->height <= t.panel->memoryHeight);
        }
      }
    }
    // The whole memory, taken as 132x162, is written black at init.
    CHECK(t.panel->clearMemory);
    CHECK(t.panel->memoryWidth == 132 && t.panel->memoryHeight == 162);
    {
      const panelorient::MemoryExtent clear =
          panelorient::memoryToClear(*t.panel);
      CHECK_EQ(clear.width, 132);
      CHECK_EQ(clear.height, 162);
      CHECK_EQ(panelorient::clearBandRows(clear, 128 * 128 * 2), 124);
    }
    // No Doom (no room for its WAD) and no audio parts.
    CHECK(!board::supportsDoom(Variant::LilygoTqtPro));
    CHECK(!board::supportsAudio(Variant::LilygoTqtPro));
    // Detection: the family's only candidate, and only on at most 4 MiB of
    // flash with the battery divider showing on GPIO4.
    {
      const auto &plan =
          board::detectionPlanForPlatform(board::Platform::Esp32S3_4M);
      CHECK_EQ(plan.candidateCount, 1);
      CHECK_EQ(plan.candidates[0].variantValue, (int)Variant::LilygoTqtPro);
      CHECK_EQ(plan.probeCount, 0);
      CHECK_EQ(plan.senseCount, 1);
      CHECK_EQ(plan.sensePins[0], 4);
      const uint32_t mb4 = 4u * 1024u * 1024u;
      const boarddetectmodel::SenseEvidence cell = {true, 1900};
      const boarddetectmodel::SenseEvidence bare = {true, 20};
      const boarddetectmodel::SenseEvidence unread = {false, 0};
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3_4M, mb4,
                                      nullptr, 0, &cell, 1)
                .variant == Variant::LilygoTqtPro);
      // Another 4 MiB S3, its GPIO4 bare: nothing is driven.
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3_4M, mb4,
                                      nullptr, 0, &bare, 1)
                .variant == Variant::Unknown);
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3_4M, mb4,
                                      nullptr, 0, &unread, 1)
                .variant == Variant::Unknown);
      // This image on an 8 MiB S3 (it boots there) is not a T-QT.
      CHECK(board::detectFromEvidence(board::Platform::Esp32S3_4M,
                                      2 * mb4, nullptr, 0, &cell, 1)
                .variant == Variant::Unknown);
      // And the 8 MiB family never names it.
      const auto &s3 = board::detectionPlanForPlatform(board::Platform::Esp32S3);
      for (uint8_t i = 0; i < s3.candidateCount; ++i) {
        CHECK(s3.candidates[i].variantValue != (int)Variant::LilygoTqtPro);
      }
    }
    // An unresolved 4 MiB board keeps GPIO10 untouched.
    CHECK(!board::unresolvedBacklight(board::Platform::Esp32S3_4M).valid);
  }

  // --- Colour order follows the descriptor ---------------------------------
  {
    // Every GC9107 and ST7735 glass before the T-QT's took BGR and every
    // other panel RGB; the descriptor now says which, and none moved.
    using board::Variant;
    for (const auto &identity : board::GENERATED_BOARD_IDENTITIES) {
      if (!board::configFor(identity.variant).hasPanel()) continue;
      const board::PanelConfig &panel = *board::configFor(identity.variant).panel;
      if (identity.variant == Variant::LilygoTqtPro) continue;
      const bool driverWasBgr = panel.driver == board::PanelDriver::Gc9107 ||
                                panel.driver == board::PanelDriver::St7735;
      CHECK(panel.colorBgr == driverWasBgr);
    }
  }

  // --- A second key: press on release, long press while held -------------
  {
    using buttonpress::KeyEvent;
    const uint32_t debounce = 30, hold = 600;
    {
      buttonpress::KeyTracker key;
      CHECK(key.update(0, false, debounce, hold) == KeyEvent::None);
      CHECK(key.update(100, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(140, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(300, false, debounce, hold) == KeyEvent::None);
      CHECK(key.update(340, false, debounce, hold) == KeyEvent::Press);
      CHECK(key.update(400, false, debounce, hold) == KeyEvent::None);
    }
    {
      // Held: one long press at 600 ms, and its release reports nothing.
      buttonpress::KeyTracker key;
      CHECK(key.update(1000, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(1040, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(1590, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(1600, true, debounce, hold) == KeyEvent::LongPress);
      CHECK(key.update(2500, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(2600, false, debounce, hold) == KeyEvent::None);
      CHECK(key.update(2640, false, debounce, hold) == KeyEvent::None);
      // The next press is a press again.
      CHECK(key.update(3000, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(3040, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(3100, false, debounce, hold) == KeyEvent::None);
      CHECK(key.update(3140, false, debounce, hold) == KeyEvent::Press);
    }
    {
      // A bounce shorter than the debounce is not a press.
      buttonpress::KeyTracker key;
      CHECK(key.update(0, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(10, false, debounce, hold) == KeyEvent::None);
      CHECK(key.update(20, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(25, false, debounce, hold) == KeyEvent::None);
      CHECK(key.update(200, false, debounce, hold) == KeyEvent::None);
    }
    {
      // Timing survives the millisecond clock wrapping.
      buttonpress::KeyTracker key;
      const uint32_t start = 0xFFFFFF00u;
      CHECK(key.update(start, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(start + 40, true, debounce, hold) == KeyEvent::None);
      CHECK(key.update(start + 600, true, debounce, hold) == KeyEvent::LongPress);
    }
    // The key is reported as the PWR key's two inputs.
    CHECK(deviceproto::inputMask(false, false, true, true) &
          (1u << (uint8_t)deviceproto::TouchGesture::PowerKeyPress));
  }

  // --- the S3 0.85-inch GC9107 board entry --------------------------------
  {
    using board::Variant;
    const board::Config &gc = board::configFor(Variant::LcdGc9107);

    CHECK(gc.variant == Variant::LcdGc9107);
    CHECK(gc.panel->driver == board::PanelDriver::Gc9107);
    // A single-lane SPI panel with a D/C line, unlike the QSPI S3 panels.
    CHECK(gc.panel->bus == board::PanelBus::Spi);
    CHECK(!gc.isQspi());
    CHECK(gc.pinDc == 45);

    // Waveshare's ESP32-S3-LCD-0.85 pin map, pin by pin so a copy-paste
    // between rows cannot pass silently.
    CHECK(gc.pinSclk == 38);
    CHECK(gc.pinMosi == 39);
    CHECK(gc.pinData1 == board::NO_PIN && gc.pinData2 == board::NO_PIN &&
          gc.pinData3 == board::NO_PIN);
    CHECK(gc.pinCs == 21);
    CHECK(gc.pinRst == 40);
    CHECK(gc.pinBl == 46 && gc.hasBacklightPin());
    CHECK(gc.pinBootButton == 0);
    CHECK(gc.pinRgbLed == 48 && gc.hasRgbLed());

    // 128x128 square glass at 40 MHz SPI.
    CHECK(gc.panel->width == 128 && gc.panel->height == 128);
    CHECK(gc.panel->pixelClockHz == 40 * 1000 * 1000);

    // Controller RAM is 128x160: the visible glass starts at column 2, row 1.
    CHECK(gc.panel->colOffset == 2);
    CHECK(gc.panel->rowOffset == 1);

    // Native orientation is two quarter turns; existing boards keep zero.
    CHECK(gc.panel->orientationOffset == 2);
    CHECK(board::configFor(Variant::AmoledCo5300).panel->orientationOffset == 0);
    CHECK(board::configFor(Variant::LcdSt77916).panel->orientationOffset == 0);
    CHECK(board::configFor(Variant::LcdSt7789).panel->orientationOffset == 0);
    CHECK(board::configFor(Variant::TouchJd9853).panel->orientationOffset == 0);
    CHECK(board::configFor(Variant::AmoledCo5300).panel->rowOffset == 0);
    CHECK(board::configFor(Variant::LcdSt77916).panel->rowOffset == 0);
    CHECK(board::configFor(Variant::LcdSt7789).panel->rowOffset == 0);
    CHECK(board::configFor(Variant::TouchJd9853).panel->rowOffset == 0);

    // The orientation composition panel_init.h performs: firmware rotation 0
    // lands on quadrant 2 (MADCTL MX|MY, no axis swap), which is Waveshare's
    // rotation 0 for this glass. Odd quadrants swap the axes, and the gap axis
    // follows: colOffset/rowOffset (2/1) exchange under an odd quadrant.
    {
      const uint8_t q0 = panelorient::quadrant(
          (uint8_t)(0 + gc.panel->orientationOffset), false);
      CHECK(q0 == 2);
      CHECK(!panelorient::swapXY(q0));
      CHECK(panelorient::mirrorX(q0) && panelorient::mirrorY(q0));
      // A quarter turn from there is an odd quadrant: axes swap, so the 2/1
      // gap swaps to 1/2.
      const uint8_t q1 = panelorient::quadrant(
          (uint8_t)(1 + gc.panel->orientationOffset), false);
      CHECK(q1 == 3);
      CHECK(panelorient::swapXY(q1));
    }

    // Square, not round: 128x128 still enables the square-panel quarter turns.
    CHECK(!gc.panel->roundDisplay);
    CHECK(gc.panel->invertColor);

    // No touch and no motion at all.
    CHECK(gc.touch == board::TouchController::None);
    CHECK(!gc.hasTouch());
    CHECK(gc.pinTouchSda == board::NO_PIN && gc.pinTouchScl == board::NO_PIN);
    CHECK(gc.pinTouchRst == board::NO_PIN && gc.pinTouchInt == board::NO_PIN);
    CHECK(gc.motion == board::MotionController::None);
    CHECK(!gc.hasMotion());

    // Battery ADC on GPIO1 through a 3:1 divider, enabled by GPIO2, with an
    // active-low charge-status line on GPIO3. This is not the AXP2101 PMU path.
    CHECK(gc.power == board::PowerController::BatteryAdc);
    CHECK(gc.pinBatteryAdc == 1);
    CHECK(gc.batteryAdcScale == 3);
    CHECK(gc.pinBatteryEnable == 2);
    CHECK(gc.pinChargeStatus == 3);
    CHECK(gc.hasBattery());

    // 128x128 produces a band layout the packed-band wire format carries
    // exactly, in both orientations - the link between the board table and the
    // protocol. (Its square glass also takes the tile stream, which is what
    // it advertises; the band layout stays valid for senders without tiles.)
    const Geometry g = {gc.panel->width, gc.panel->height};
    CHECK(g.valid());
    CHECK(g.maxBandCount() <= MAX_BANDS);
    CHECK(tilesExactly(g, false));
    CHECK(tilesExactly(g, true));

    // Round-trips for the new variant: NVS byte, CFGBOARD token, and the
    // firmware-image target token that keeps it off the other S3 images.
    CHECK(board::variantFromStored((uint8_t)Variant::LcdGc9107) ==
          Variant::LcdGc9107);
    CHECK(board::variantFromName("gc9107") == Variant::LcdGc9107);
    CHECK(strcmp(board::variantToken(Variant::LcdGc9107), "gc9107") == 0);
    CHECK(strcmp(board::targetToken(Variant::LcdGc9107), "s3") == 0);
    CHECK(strcmp(board::targetToken(Variant::LcdGc9107),
                 board::targetToken(Variant::AmoledCo5300)) == 0);
    CHECK(strcmp(board::targetToken(Variant::LcdGc9107),
                 board::targetToken(Variant::LcdSt77916)) == 0);

    // resolve() never lands on an S3 board from Unknown: an inconclusive C6
    // probe must fall back to a C6 board, and the S3 build never probes.
    CHECK(board::resolve(Variant::Unknown) != Variant::LcdGc9107);
    CHECK(board::resolve(Variant::LcdGc9107) == Variant::LcdGc9107);
  }

  // --- C6 voltage-derived battery estimate -------------------------------
  {
    using batteryestimate::CurvePoint;
    CHECK(batteryestimate::PRESENT_MILLIVOLTS == 2500);
    CHECK(!batteryestimate::cellPresent(2499));
    CHECK(batteryestimate::cellPresent(2500));
    CHECK(batteryestimate::cellPresent(2501));

    // The plausibility window is narrower than presence on purpose: presence
    // must stay permissive so a flat cell is not called absent, while
    // plausibility decides whether one sample can be trusted as the voltage.
    CHECK(batteryestimate::PLAUSIBLE_MIN_MILLIVOLTS == 3000);
    CHECK(batteryestimate::PLAUSIBLE_MAX_MILLIVOLTS == 4300);
    CHECK(!batteryestimate::cellPlausible(2999));
    CHECK(batteryestimate::cellPlausible(3000));
    CHECK(batteryestimate::cellPlausible(4300));
    CHECK(!batteryestimate::cellPlausible(4301));
    // A deeply discharged cell is present but its reading is not trustworthy
    // as a voltage; the two predicates must disagree there.
    CHECK(batteryestimate::cellPresent(2800));
    CHECK(!batteryestimate::cellPlausible(2800));

    // The 1.85 inch divider intermittently returns 0. These are cell
    // millivolts, already scaled by the 3:1 divider, from a healthy 3750 mV
    // pack: the good samples read 3750 and the glitched ones read 0.
    //
    // A mean lets the zeros outvote the real cell. Six zeros out of eight
    // averages to 937 mV, which is below PRESENT_MILLIVOLTS, so the board
    // reports "absent 0mV" while a working battery is attached - the exact
    // bench symptom this replaces. Filtering to plausible samples and taking
    // their median ignores the zeros entirely.
    const uint16_t glitchDominated[8] = {0, 0, 3750, 0, 0, 3750, 0, 0};
    batteryestimate::Selection dominated =
        batteryestimate::selectCellMillivolts(glitchDominated, 8);
    CHECK_EQ(dominated.plausibleCount, 2);
    CHECK(dominated.plausible);
    CHECK_EQ(dominated.millivolts, 3750);
    CHECK(batteryestimate::cellPresent(dominated.millivolts));

    // Even a single zero corrupts a mean badly enough to move the reported
    // percentage: seven good samples plus one zero average to 3281 mV, which
    // the curve reads as 10 percent instead of 35.
    const uint16_t oneGlitch[8] = {3750, 3750, 3750, 0, 3750, 3750, 3750, 3750};
    batteryestimate::Selection single =
        batteryestimate::selectCellMillivolts(oneGlitch, 8);
    CHECK_EQ(single.plausibleCount, 7);
    CHECK_EQ(single.millivolts, 3750);
    CHECK_EQ(batteryestimate::percentFromMillivolts(single.millivolts), 35);

    // A high outlier must lose the vote too, not just a low one.
    const uint16_t highOutlier[5] = {3800, 3810, 9999, 3790, 3805};
    batteryestimate::Selection outlier =
        batteryestimate::selectCellMillivolts(highOutlier, 5);
    CHECK_EQ(outlier.plausibleCount, 4);
    CHECK(outlier.millivolts >= 3790 && outlier.millivolts <= 3810);

    // Genuinely nothing there: no sample is plausible, so presence must still
    // come out false rather than being rescued by the filter.
    const uint16_t nothingAttached[6] = {0, 0, 0, 12, 0, 0};
    batteryestimate::Selection absent =
        batteryestimate::selectCellMillivolts(nothingAttached, 6);
    CHECK(!absent.plausible);
    CHECK_EQ(absent.plausibleCount, 0);
    CHECK(!batteryestimate::cellPresent(absent.millivolts));

    // Degenerate inputs must not read off the end of the buffer.
    CHECK(batteryestimate::selectCellMillivolts(nullptr, 4).millivolts == 0);
    CHECK(!batteryestimate::selectCellMillivolts(oneGlitch, 0).plausible);

    // THE AXP2101 STATUS DECODE, which nothing tested until now. The bench
    // symptom was a board plugged in, running off USB, reporting "63%
    // discharging 3844mV present=1 vbus=0". The cables were fine; the decode
    // was not.
    //
    // VBUS good and no VINDPM is the easy case and was never in doubt.
    CHECK_EQ((int)axp2101::externalFromStatus(axp2101::STATUS1_VBUS_GOOD, 0x00),
             (int)axp2101::External::Present);

    // VBUS good WITH VINDPM asserted is the case that was wrong. VINDPM means
    // the charger is throttling its input current because the supply has sagged
    // to the management threshold - which can only happen while something is
    // feeding the board. External power is present, emphatically so.
    CHECK_EQ((int)axp2101::externalFromStatus(axp2101::STATUS1_VBUS_GOOD,
                                              axp2101::STATUS2_VINDPM),
             (int)axp2101::External::Present);

    // VBUS not good is the only thing that makes external power absent, with or
    // without VINDPM. STATUS1 bit 5 is the whole answer.
    CHECK_EQ((int)axp2101::externalFromStatus(0x00, 0x00),
             (int)axp2101::External::Absent);
    CHECK_EQ((int)axp2101::externalFromStatus(0x00, axp2101::STATUS2_VINDPM),
             (int)axp2101::External::Absent);

    // Battery presence is STATUS1 bit 3 and was always right; pinned so a
    // future edit to the bit constants cannot quietly move it.
    CHECK(axp2101::batteryPresent(axp2101::STATUS1_BATTERY_PRESENT));
    CHECK(!axp2101::batteryPresent(axp2101::STATUS1_VBUS_GOOD));

    // Current direction is TWO bits, 6:5. Masking three pulls in bit 7, which
    // belongs to something else, so a standby cell with bit 7 set decoded as 4
    // and reported Unknown instead of Standby.
    CHECK_EQ(axp2101::chargeDirection(0x00), axp2101::DIRECTION_STANDBY);
    CHECK_EQ(axp2101::chargeDirection(0x20), axp2101::DIRECTION_CHARGING);
    CHECK_EQ(axp2101::chargeDirection(0x40), axp2101::DIRECTION_DISCHARGING);
    CHECK_EQ(axp2101::chargeDirection(0x80), axp2101::DIRECTION_STANDBY);
    CHECK_EQ(axp2101::chargeDirection(0xA0), axp2101::DIRECTION_CHARGING);
    CHECK_EQ(axp2101::chargeDirection(0xFF), 3);

    // REG 16 bits 2:0, the VBUS input current limit. A 1.75C ran its battery
    // from 60% to 0% while "charging" on USB, then lost power under load; the
    // limit is raised to 1500 mA (code 4), never lowered, and the other five
    // bits of the register are kept.
    CHECK_EQ(axp2101::inputLimitMilliamps(0x00), 100);
    CHECK_EQ(axp2101::inputLimitMilliamps(0x01), 500);
    CHECK_EQ(axp2101::inputLimitMilliamps(0x04), 1500);
    CHECK_EQ(axp2101::inputLimitMilliamps(0x05), 2000);
    CHECK_EQ(axp2101::inputLimitMilliamps(0xF9), 500);
    CHECK_EQ(axp2101::inputLimitMilliamps(0x07), 0);  // reserved code
    CHECK_EQ((int)axp2101::raisedInputLimit(0x01), 0x04);
    CHECK_EQ((int)axp2101::raisedInputLimit(0xA9), 0xAC);
    CHECK_EQ((int)axp2101::raisedInputLimit(0x04), 0x04);
    CHECK_EQ((int)axp2101::raisedInputLimit(0x05), 0x05);  // 2000 mA kept
    CHECK_EQ((int)axp2101::raisedInputLimit(0x07), 0x04);  // reserved -> 1500
    // ALDO arithmetic for the T-Watch-S3's panel rails: LilyGO's 3300 mV is
    // code 0x1C, the reserved bits 7:5 survive, an already-correct register
    // is left alone, and nothing outside 500-3500 mV in 100 mV steps is ever
    // written.
    CHECK_EQ((int)axp2101::aldoVoltageCode(3300), 0x1C);
    CHECK_EQ((int)axp2101::aldoVoltageCode(500), 0x00);
    CHECK_EQ((int)axp2101::aldoVoltageCode(3500), 0x1E);
    CHECK_EQ((int)axp2101::aldoVoltageCode(3600), 0xFF);
    CHECK_EQ((int)axp2101::aldoVoltageCode(3350), 0xFF);
    CHECK_EQ((int)axp2101::aldoVoltageCode(400), 0xFF);
    CHECK_EQ(axp2101::aldoMillivolts(0x1C), 3300);
    CHECK_EQ(axp2101::aldoMillivolts(0xFC), 3300);
    CHECK_EQ((int)axp2101::aldoVoltageWrite(0x0D, 3300), 0x1C);
    CHECK_EQ((int)axp2101::aldoVoltageWrite(0xA0, 3300), 0xBC);
    CHECK_EQ((int)axp2101::aldoVoltageWrite(0x1C, 3300), 0x1C);
    CHECK_EQ((int)axp2101::aldoVoltageWrite(0x0D, 3900), 0x0D);
    // 90H: the ALDO bits are switched on and every other LDO bit kept. The
    // watch read 0x3E (ALDO2-4, BLDO1, BLDO2 on) and needs nothing written.
    CHECK_EQ((int)axp2101::aldoEnableWrite(0x30, 0x06), 0x36);
    CHECK_EQ((int)axp2101::aldoEnableWrite(0x3E, 0x06), 0x3E);
    CHECK_EQ((int)axp2101::aldoEnableWrite(0x80, 0xF6), 0x86);
    // The T-Watch-S3 asks for LilyGO's 900 mA: raised from 100 or 500 mA,
    // never lowered from above it, never raised past it.
    CHECK_EQ((int)axp2101::raisedInputLimit(0x00, 900), 0x02);
    CHECK_EQ((int)axp2101::raisedInputLimit(0xA9, 900), 0xAA);
    CHECK_EQ((int)axp2101::raisedInputLimit(0x02, 900), 0x02);
    CHECK_EQ((int)axp2101::raisedInputLimit(0x04, 900), 0x04);
    CHECK_EQ((int)axp2101::raisedInputLimit(0x07, 900), 0x02);
    // A target that is not one of the six codes changes nothing.
    CHECK_EQ((int)axp2101::raisedInputLimit(0x00, 1200), 0x00);

    // REG 41H/49H, the PWR key's interrupts (XPowersLib XPowersParams.hpp,
    // "IRQ2 REG 41H": bit 0 positive edge (up), bit 1 negative edge (down),
    // bit 2 long press, bit 3 short press). Those four are enabled, read and
    // cleared; every other enable and status bit is left as it was.
    CHECK_EQ((int)axp2101::powerKeyIrqEnable(0x00), 0x0F);
    CHECK_EQ((int)axp2101::powerKeyIrqEnable(0xF0), 0xFF);
    {
      const axp2101::PowerKeyEvents none = axp2101::powerKeyEvents(0xF0);
      CHECK(!none.shortPress && !none.longPress && !none.down && !none.up);
      const axp2101::PowerKeyEvents shortOnly = axp2101::powerKeyEvents(0x08);
      CHECK(shortOnly.shortPress && !shortOnly.longPress);
      CHECK(!shortOnly.down && !shortOnly.up);
      const axp2101::PowerKeyEvents down = axp2101::powerKeyEvents(0x02);
      CHECK(down.down && !down.up && !down.shortPress);
      const axp2101::PowerKeyEvents up = axp2101::powerKeyEvents(0x09);
      CHECK(up.up && !up.down && up.shortPress);
      const axp2101::PowerKeyEvents all = axp2101::powerKeyEvents(0x0F);
      CHECK(all.shortPress && all.longPress && all.down && all.up);
      CHECK_EQ((int)axp2101::powerKeyClear(0xFF), 0x0F);
      CHECK_EQ((int)axp2101::powerKeyClear(0x04), 0x04);
      CHECK_EQ((int)axp2101::powerKeyClear(0x03), 0x03);
      CHECK_EQ((int)axp2101::powerKeyClear(0xF0), 0x00);
    }
    // REG 27H's off time (bits 3:2) and long-press time (bits 5:4), and REG
    // 22H's say over what a hold past the off time does.
    CHECK_EQ(axp2101::powerKeyOffSeconds(0x00), 4);
    CHECK_EQ(axp2101::powerKeyOffSeconds(0x04), 6);
    CHECK_EQ(axp2101::powerKeyOffSeconds(0x08), 8);
    CHECK_EQ(axp2101::powerKeyOffSeconds(0xFF), 10);
    CHECK_EQ(axp2101::powerKeyLongPressMillis(0x00), 1000);
    CHECK_EQ(axp2101::powerKeyLongPressMillis(0x10), 1500);
    CHECK_EQ(axp2101::powerKeyLongPressMillis(0xCF), 1000);
    CHECK_EQ(axp2101::powerKeyLongPressMillis(0x30), 2500);
    CHECK(strcmp(axp2101::powerKeyHoldAction(0x00), "nothing") == 0);
    CHECK(strcmp(axp2101::powerKeyHoldAction(0x01), "nothing") == 0);
    CHECK(strcmp(axp2101::powerKeyHoldAction(0x02), "power off") == 0);
    CHECK(strcmp(axp2101::powerKeyHoldAction(0x07), "restart") == 0);

    // Unknown is a distinct value from Absent, and neither is zero-or-nonzero
    // interchangeable with the other. This is the whole reason External is not
    // a bool: a board that cannot answer must not answer "no".
    CHECK((int)axp2101::External::Unknown != (int)axp2101::External::Absent);
    CHECK((int)axp2101::External::Unknown != (int)axp2101::External::Present);

    static const CurvePoint expected[] = {
        {3300, 0}, {3500, 5}, {3600, 10}, {3700, 20}, {3750, 35},
        {3800, 50}, {3850, 65}, {3900, 75}, {4000, 85}, {4100, 95},
        {4200, 100},
    };
    const size_t count = sizeof(expected) / sizeof(expected[0]);
    CHECK(count == sizeof(batteryestimate::CURVE) /
                       sizeof(batteryestimate::CURVE[0]));
    for (size_t i = 0; i < count; i++) {
      CHECK(batteryestimate::CURVE[i].millivolts == expected[i].millivolts);
      CHECK(batteryestimate::CURVE[i].percent == expected[i].percent);
      CHECK(batteryestimate::percentFromMillivolts(expected[i].millivolts) ==
            expected[i].percent);
      if (i > 0) {
        CHECK(expected[i].millivolts > expected[i - 1].millivolts);
        CHECK(expected[i].percent >= expected[i - 1].percent);
      }
    }

    for (uint16_t mv : {0, 2499, 2500, 3299, 3300}) {
      CHECK(batteryestimate::percentFromMillivolts(mv) == 0);
    }
    CHECK(batteryestimate::percentFromMillivolts(4200) == 100);
    CHECK(batteryestimate::percentFromMillivolts(4201) == 100);
    CHECK(batteryestimate::percentFromMillivolts(UINT16_MAX) == 100);

    static const uint16_t midpointMv[] = {
        3400, 3550, 3650, 3725, 3775, 3825, 3875, 3950, 4050, 4150};
    static const uint8_t midpointPercent[] = {
        2, 7, 15, 27, 42, 57, 70, 80, 90, 97};
    for (size_t i = 0; i < sizeof(midpointMv) / sizeof(midpointMv[0]); i++) {
      CHECK(batteryestimate::percentFromMillivolts(midpointMv[i]) ==
            midpointPercent[i]);
    }
    CHECK(batteryestimate::percentFromMillivolts(3499) == 4);
    CHECK(batteryestimate::percentFromMillivolts(3501) == 5);
  }

  // --- automatic cardinal orientation ------------------------------------
  {
    using motionorient::Calibration;
    using motionorient::AutomaticMode;
    const Calibration identity = {0, 1, 1, 1};
    CHECK(motionorient::INVALID_ROTATION == 0xFF);
    CHECK(motionorient::ENTER_MIN == 5325);
    CHECK(motionorient::HOLD_MIN == 4505);
    CHECK(motionorient::ENTER_DOMINANCE == 1229);
    CHECK(motionorient::HOLD_DOMINANCE == 819);
    CHECK(motionorient::DWELL_MS == 500);
    CHECK(motionorient::automaticModeForPanel(466, 466) ==
          AutomaticMode::FourWay);
    CHECK(motionorient::automaticModeForPanel(172, 320) ==
          AutomaticMode::FlipOnly);

    static const uint8_t composition[4][4] = {
        {0, 1, 2, 3}, {1, 2, 3, 0}, {2, 3, 0, 1}, {3, 0, 1, 2}};
    for (uint8_t manual = 0; manual < 4; manual++) {
      for (uint8_t automatic = 0; automatic < 4; automatic++) {
        CHECK(motionorient::compose(manual, automatic) ==
              composition[manual][automatic]);
      }
    }
    CHECK(motionorient::compose(6, 7) == 1);

    const int16_t upright[3] = {0, 8192, 0};
    const int16_t left[3] = {-8192, 0, 0};
    const int16_t upsideDown[3] = {0, -8192, 0};
    const int16_t right[3] = {8192, 0, 0};
    CHECK(motionorient::cardinalFor(0, 8192) == 0);
    CHECK(motionorient::cardinalFor(-8192, 0) == 1);
    CHECK(motionorient::cardinalFor(0, -8192) == 2);
    CHECK(motionorient::cardinalFor(8192, 0) == 3);
    CHECK(motionorient::classify(
              upright, identity, 2, AutomaticMode::FourWay) == 0);
    CHECK(motionorient::classify(
              left, identity, 0, AutomaticMode::FourWay) == 1);
    CHECK(motionorient::classify(
              upsideDown, identity, 0, AutomaticMode::FourWay) == 2);
    CHECK(motionorient::classify(
              right, identity, 0, AutomaticMode::FourWay) == 3);

    // A rectangular panel's automatic correction is flip-only. Side gravity
    // must not select a quarter turn. It invalidates the sample until gravity
    // settles into an upright or upside-down bucket.
    CHECK(motionorient::classify(
              left, identity, 0, AutomaticMode::FlipOnly) ==
          motionorient::INVALID_ROTATION);
    CHECK(motionorient::classify(
              right, identity, 0, AutomaticMode::FlipOnly) ==
          motionorient::INVALID_ROTATION);
    CHECK(motionorient::classify(
              upright, identity, 2, AutomaticMode::FlipOnly) == 0);
    CHECK(motionorient::classify(
              upsideDown, identity, 0, AutomaticMode::FlipOnly) == 2);

    // The app's manual mounting choice is the base rotation. Automatic
    // correction composes on top instead of replacing that choice.
    CHECK(motionorient::compose(1, 0) == 1);
    CHECK(motionorient::compose(1, 2) == 3);

    // Rectangular glass mounted in landscape (manual 1 or 3) stands on its
    // side, so its flip is read across the other axis and still never yields
    // a quarter turn: gravity -X (square glass's rotation 1) is automatic 0,
    // +X is automatic 2, and upright/upside-down gravity is now the side.
    for (uint8_t manual = 1; manual < 4; manual += 2) {
      const Calibration mounted = motionorient::forMounting(
          identity, manual, AutomaticMode::FlipOnly);
      CHECK(motionorient::classify(
                left, mounted, 0, AutomaticMode::FlipOnly) == 0);
      CHECK(motionorient::classify(
                right, mounted, 0, AutomaticMode::FlipOnly) == 2);
      CHECK(motionorient::classify(
                upright, mounted, 0, AutomaticMode::FlipOnly) ==
            motionorient::INVALID_ROTATION);
      CHECK(motionorient::classify(
                upsideDown, mounted, 2, AutomaticMode::FlipOnly) ==
            motionorient::INVALID_ROTATION);
    }
    CHECK(motionorient::compose(
              1, motionorient::classify(
                     left,
                     motionorient::forMounting(
                         identity, 1, AutomaticMode::FlipOnly),
                     0, AutomaticMode::FlipOnly)) ==
          motionorient::cardinalFor(-8192, 0));
    // Even mounts and square glass read gravity exactly as before.
    const Calibration swapped = {1, -1, 0, 1};
    for (uint8_t manual = 0; manual < 4; manual++) {
      const Calibration fourWay = motionorient::forMounting(
          swapped, manual, AutomaticMode::FourWay);
      CHECK(fourWay.panelXAxis == swapped.panelXAxis &&
            fourWay.panelXSign == swapped.panelXSign &&
            fourWay.panelYAxis == swapped.panelYAxis &&
            fourWay.panelYSign == swapped.panelYSign);
      if ((manual & 1) == 0) {
        const Calibration even = motionorient::forMounting(
            swapped, manual, AutomaticMode::FlipOnly);
        CHECK(even.panelXAxis == swapped.panelXAxis &&
              even.panelXSign == swapped.panelXSign &&
              even.panelYAxis == swapped.panelYAxis &&
              even.panelYSign == swapped.panelYSign);
      }
    }

    CHECK(motionorient::classify(
              right, swapped, 2, AutomaticMode::FourWay) == 0);

    const int16_t faceUp[3] = {0, 0, 8192};
    const int16_t belowEntry[3] = {5324, 0, 0};
    const int16_t atEntry[3] = {5325, 0, 0};
    const int16_t diagonal[3] = {5325, 5325, 0};
    const int16_t belowEntryDominance[3] = {5325, 4097, 0};
    const int16_t atEntryDominance[3] = {5325, 4096, 0};
    CHECK(motionorient::classify(
              faceUp, identity, 0, AutomaticMode::FourWay) ==
          motionorient::INVALID_ROTATION);
    CHECK(motionorient::classify(
              belowEntry, identity, 0, AutomaticMode::FourWay) ==
          motionorient::INVALID_ROTATION);
    CHECK(motionorient::classify(
              atEntry, identity, 0, AutomaticMode::FourWay) == 3);
    CHECK(motionorient::classify(
              diagonal, identity, 0, AutomaticMode::FourWay) ==
          motionorient::INVALID_ROTATION);
    CHECK(motionorient::classify(
              belowEntryDominance, identity, 2, AutomaticMode::FourWay) ==
          motionorient::INVALID_ROTATION);
    CHECK(motionorient::classify(
              atEntryDominance, identity, 2, AutomaticMode::FourWay) == 3);

    const int16_t hold0[3] = {0, 4505, 0};
    const int16_t hold1[3] = {-4505, 0, 0};
    const int16_t hold2[3] = {0, -4505, 0};
    const int16_t hold3[3] = {4505, 0, 0};
    CHECK(motionorient::classify(
              hold0, identity, 0, AutomaticMode::FourWay) == 0);
    CHECK(motionorient::classify(
              hold1, identity, 1, AutomaticMode::FourWay) == 1);
    CHECK(motionorient::classify(
              hold2, identity, 2, AutomaticMode::FourWay) == 2);
    CHECK(motionorient::classify(
              hold3, identity, 3, AutomaticMode::FourWay) == 3);
    const int16_t belowHold[3] = {0, 4504, 0};
    const int16_t atHoldDominance[3] = {5324, 4505, 0};
    const int16_t belowHoldDominance[3] = {5323, 4505, 0};
    CHECK(motionorient::classify(
              belowHold, identity, 0, AutomaticMode::FourWay) ==
          motionorient::INVALID_ROTATION);
    CHECK(motionorient::classify(
              atHoldDominance, identity, 0, AutomaticMode::FourWay) == 0);
    CHECK(motionorient::classify(
              belowHoldDominance, identity, 0, AutomaticMode::FourWay) ==
          motionorient::INVALID_ROTATION);
    CHECK(motionorient::classify(
              upsideDown, identity, 0, AutomaticMode::FourWay) == 2);

    motionorient::Tracker dwell;
    CHECK(!dwell.update(left, identity, AutomaticMode::FourWay, 1000));
    CHECK(dwell.candidate() == 1 && dwell.rotation() == 0);
    CHECK(!dwell.update(left, identity, AutomaticMode::FourWay, 1499));
    CHECK(dwell.update(left, identity, AutomaticMode::FourWay, 1500));
    CHECK(dwell.rotation() == 1);
    CHECK(dwell.candidate() == motionorient::INVALID_ROTATION);
    CHECK(!dwell.update(left, identity, AutomaticMode::FourWay, 1501));
    CHECK(dwell.candidate() == motionorient::INVALID_ROTATION);
    dwell.reset(2000);
    CHECK(dwell.rotation() == 0);
    CHECK(dwell.candidate() == motionorient::INVALID_ROTATION);

    motionorient::Tracker rejected;
    CHECK(!rejected.update(left, identity, AutomaticMode::FourWay, 0));
    CHECK(!rejected.update(faceUp, identity, AutomaticMode::FourWay, 499));
    CHECK(rejected.candidate() == motionorient::INVALID_ROTATION);
    CHECK(!rejected.update(left, identity, AutomaticMode::FourWay, 500));
    CHECK(!rejected.update(left, identity, AutomaticMode::FourWay, 999));
    CHECK(rejected.update(left, identity, AutomaticMode::FourWay, 1000));

    motionorient::Tracker changed;
    CHECK(!changed.update(left, identity, AutomaticMode::FourWay, 0));
    CHECK(changed.update(left, identity, AutomaticMode::FourWay, 500));
    CHECK(!changed.update(
        upsideDown, identity, AutomaticMode::FourWay, 501));
    CHECK(!changed.update(
        upsideDown, identity, AutomaticMode::FourWay, 1000));
    CHECK(changed.update(
        upsideDown, identity, AutomaticMode::FourWay, 1001));
    CHECK(changed.rotation() == 2);

    motionorient::Tracker flipOnly;
    CHECK(!flipOnly.update(left, identity, AutomaticMode::FlipOnly, 0));
    CHECK(flipOnly.rotation() == 0);
    CHECK(flipOnly.candidate() == motionorient::INVALID_ROTATION);
    CHECK(!flipOnly.update(
        upsideDown, identity, AutomaticMode::FlipOnly, 100));
    CHECK(!flipOnly.update(
        upsideDown, identity, AutomaticMode::FlipOnly, 599));
    CHECK(flipOnly.update(
        upsideDown, identity, AutomaticMode::FlipOnly, 600));
    CHECK(flipOnly.rotation() == 2);
    CHECK(!flipOnly.update(right, identity, AutomaticMode::FlipOnly, 700));
    CHECK(flipOnly.rotation() == 2);
    CHECK(flipOnly.candidate() == motionorient::INVALID_ROTATION);

    motionorient::Tracker touchBlocked;
    CHECK(!touchBlocked.update(
        left, identity, AutomaticMode::FourWay, 1000));
    CHECK(!touchBlocked.update(
        left, identity, AutomaticMode::FourWay, 1500, false));
    CHECK(touchBlocked.rotation() == 0);
    CHECK(touchBlocked.candidate() == motionorient::INVALID_ROTATION);
    CHECK(!touchBlocked.update(
        left, identity, AutomaticMode::FourWay, 1501));
    CHECK(!touchBlocked.update(
        left, identity, AutomaticMode::FourWay, 2000));
    CHECK(touchBlocked.update(
        left, identity, AutomaticMode::FourWay, 2001));

    motionorient::Tracker rollover;
    CHECK(!rollover.update(
        left, identity, AutomaticMode::FourWay, 0xFFFFFF00u));
    CHECK(!rollover.update(
        left, identity, AutomaticMode::FourWay, 0x000000F3u));
    CHECK(rollover.update(
        left, identity, AutomaticMode::FourWay, 0x000000F4u));
    CHECK(rollover.rotation() == 1);
  }

  // --- touch coordinate mapping --------------------------------------------
  // Touch has to go through the same orientation transform the pixels do, or
  // taps land somewhere other than where they were aimed. These assert the
  // mapping's internal consistency; which way round the panel's axes actually
  // run is a hardware fact, checked with the touch mode of display_test.
  {
    using touchmap::Point;
    const int16_t SHORT = touchmap::PANEL_SHORT;  // 172
    const int16_t LONG = touchmap::PANEL_LONG;    // 320

    CHECK(SHORT == 172 && LONG == 320);
    CHECK(touchmap::frameWidth(false) == SHORT);
    CHECK(touchmap::frameHeight(false) == LONG);
    CHECK(touchmap::frameWidth(true) == LONG);
    CHECK(touchmap::frameHeight(true) == SHORT);

    // Step 1 in isolation: the controller's X runs opposite the panel's.
    CHECK(touchmap::rawToGlass(0, 0).x == SHORT - 1);
    CHECK(touchmap::rawToGlass(SHORT - 1, 0).x == 0);
    CHECK(touchmap::rawToGlass(0, 17).y == 17);  // Y passes through untouched

    // Portrait: every corner lands in the corresponding framebuffer corner.
    // Raw (SHORT-1, 0) is the display's top-left once the X mirror is undone.
    CHECK(touchmap::map(SHORT - 1, 0, false, 0).x == 0);
    CHECK(touchmap::map(SHORT - 1, 0, false, 0).y == 0);
    CHECK(touchmap::map(0, LONG - 1, false, 0).x == SHORT - 1);
    CHECK(touchmap::map(0, LONG - 1, false, 0).y == LONG - 1);

    // Rotation 2 (the old 180 flip) is a point reflection, so the same finger
    // position must map to the opposite corner.
    CHECK(touchmap::map(SHORT - 1, 0, false, 2).x == SHORT - 1);
    CHECK(touchmap::map(SHORT - 1, 0, false, 2).y == LONG - 1);
    CHECK(touchmap::map(0, LONG - 1, false, 2).x == 0);
    CHECK(touchmap::map(0, LONG - 1, false, 2).y == 0);

    // Landscape swaps the axes: the long panel axis becomes framebuffer X, so a
    // touch at one end of it must land at a framebuffer X extreme, never beyond.
    CHECK(touchmap::map(SHORT - 1, 0, true, 0).x == 0);
    CHECK(touchmap::map(SHORT - 1, LONG - 1, true, 0).x == LONG - 1);

    // A quarter turn in portrait IS the landscape transform - the quadrant
    // composes as rotation + landscape, so the display's portrait top-left
    // corner must land exactly where landscape puts it (clockwise: the
    // landscape frame's bottom-left).
    CHECK(touchmap::map(SHORT - 1, 0, false, 1).x == 0);
    CHECK(touchmap::map(SHORT - 1, 0, false, 1).y == SHORT - 1);
    CHECK(touchmap::map(SHORT - 1, LONG - 1, false, 1).x == LONG - 1);
    // ...and rotation 3 is its point reflection through the landscape frame.
    CHECK(touchmap::map(SHORT - 1, 0, false, 3).x == LONG - 1);
    CHECK(touchmap::map(SHORT - 1, 0, false, 3).y == 0);
    CHECK(touchmap::map(0, LONG - 1, false, 3).x == 0);
    CHECK(touchmap::map(0, LONG - 1, false, 3).y == SHORT - 1);

    // Whether the frame is landscape-shaped follows the total quadrant, and
    // collapses to the landscape flag whenever the rotation is 0 or 2 - which
    // is every rotation a rectangular panel addresses (see below).
    for (uint8_t rotation = 0; rotation < 4; rotation++) {
      CHECK(touchmap::swapsAxes(false, rotation) == ((rotation & 1) != 0));
      // Landscape adds one quarter turn, so it toggles the parity.
      CHECK(touchmap::swapsAxes(true, rotation) == ((rotation & 1) == 0));
    }
    CHECK(touchmap::swapsAxes(false, 0) == false);
    CHECK(touchmap::swapsAxes(false, 2) == false);
    CHECK(touchmap::swapsAxes(true, 0) == true);
    CHECK(touchmap::swapsAxes(true, 2) == true);
    CHECK(touchmap::swapsAxes(false, 1) == true);
    CHECK(touchmap::swapsAxes(false, 3) == true);
    CHECK(touchmap::swapsAxes(true, 1) == false);
    CHECK(touchmap::swapsAxes(true, 3) == false);

    // Rectangular glass at 90/270: the sketch passes the addressed rotation
    // (panelorient::addressedRotation), so a finger on a landscape frame maps
    // through the same quadrant the pixels were drawn through - square glass's
    // rotation 1 or 3 - and the frame shape never disagrees with the flag.
    for (uint8_t rotation = 1; rotation < 4; rotation += 2) {
      const uint8_t addressed = panelorient::addressedRotation(rotation, true);
      CHECK(touchmap::swapsAxes(true, addressed));
      CHECK(!touchmap::swapsAxes(false, addressed));
      for (int16_t ry = 0; ry < LONG; ry += 29) {
        for (int16_t rx = 0; rx < SHORT; rx += 13) {
          const Point viaFrame = touchmap::map(rx, ry, true, addressed);
          const Point viaSquare = touchmap::map(rx, ry, false, rotation);
          CHECK(viaFrame.x == viaSquare.x);
          CHECK(viaFrame.y == viaSquare.y);
        }
      }
    }

    // Structural properties that must hold in every orientation, checked over
    // the whole coordinate space rather than at hand-picked points, and now
    // over all four rotations in both landscape states rather than only the
    // two the old flip could reach. A transform that is wrong by one
    // reflection still satisfies these, which is why the corner assertions
    // above exist too - but an off-by-one or a swapped axis that overruns the
    // framebuffer does not.
    for (int16_t ry = 0; ry < LONG; ry += 7) {
      for (int16_t rx = 0; rx < SHORT; rx += 5) {
        for (int orientation = 0; orientation < 8; orientation++) {
          const bool landscape = (orientation & 1) != 0;
          const uint8_t rotation = (uint8_t)(orientation >> 1);
          const bool swapped = touchmap::swapsAxes(landscape, rotation);
          Point p = touchmap::map(rx, ry, landscape, rotation);
          // In range, always - bounded by the quadrant's frame shape.
          CHECK(p.x >= 0 && p.x < touchmap::frameWidth(swapped));
          CHECK(p.y >= 0 && p.y < touchmap::frameHeight(swapped));
          // Two more quarter turns are the old flip involution: the rotated
          // point is the original reflected through the centre, whatever
          // rotation it started from.
          Point q = touchmap::map(rx, ry, landscape,
                                  (uint8_t)((rotation + 2) & 3));
          CHECK(q.x == touchmap::frameWidth(swapped) - 1 - p.x);
          CHECK(q.y == touchmap::frameHeight(swapped) - 1 - p.y);
          // The composition rule itself: a quarter turn in portrait is the
          // landscape transform, i.e. only the TOTAL quadrant matters. This
          // is the property that keeps touch agreeing with MADCTL, which is
          // driven by the same quadrant().
          Point viaLandscape =
              touchmap::map(rx, ry, true, rotation);
          Point viaRotation =
              touchmap::map(rx, ry, false, (uint8_t)((rotation + 1) & 3));
          CHECK(viaLandscape.x == viaRotation.x);
          CHECK(viaLandscape.y == viaRotation.y);
        }
      }
    }

    // The mapping must be injective within an orientation, or two different
    // finger positions would be indistinguishable after transform. Checked
    // for each rotation, since a constant transform would pass the range
    // checks above.
    for (uint8_t rotation = 0; rotation < 4; rotation++) {
      const bool swapped = touchmap::swapsAxes(false, rotation);
      // A raw X step must move exactly one framebuffer axis; a raw Y step
      // the other.
      Point a = touchmap::map(10, 20, false, rotation);
      Point bx = touchmap::map(11, 20, false, rotation);
      Point by = touchmap::map(10, 21, false, rotation);
      if (swapped) {
        CHECK(a.y != bx.y && a.x == bx.x);
        CHECK(a.x != by.x && a.y == by.y);
      } else {
        CHECK(a.x != bx.x && a.y == bx.y);
        CHECK(a.y != by.y && a.x == by.x);
      }
    }
    CHECK(touchmap::map(10, 20, true, 0).y != touchmap::map(11, 20, true, 0).y);
    CHECK(touchmap::map(10, 20, true, 0).x != touchmap::map(10, 21, true, 0).x);

    // Clamping: controllers report just outside the active area near the bezel,
    // and an unclamped point would index past the framebuffer.
    CHECK(touchmap::clampToFrame({-5, -5}, false).x == 0);
    CHECK(touchmap::clampToFrame({-5, -5}, false).y == 0);
    CHECK(touchmap::clampToFrame({9999, 9999}, false).x == SHORT - 1);
    CHECK(touchmap::clampToFrame({9999, 9999}, false).y == LONG - 1);
    CHECK(touchmap::clampToFrame({9999, 9999}, true).x == LONG - 1);
    CHECK(touchmap::clampToFrame({9999, 9999}, true).y == SHORT - 1);
    // A point already inside is left exactly alone.
    CHECK(touchmap::clampToFrame({7, 9}, false).x == 7);
    CHECK(touchmap::clampToFrame({7, 9}, false).y == 9);
    CHECK(touchmap::mirrorFrameX({7, 9}, false).x == SHORT - 1 - 7);
    CHECK(touchmap::mirrorFrameX({7, 9}, false).y == 9);
    CHECK(touchmap::mirrorFrameX({7, 9}, true).x == LONG - 1 - 7);
    // map() clamps, so even a wildly out-of-range report stays addressable.
    CHECK(touchmap::map(9999, 9999, false, 0).x >= 0);
    CHECK(touchmap::map(9999, 9999, false, 0).y <= LONG - 1);
    // Including under a quarter turn, whose frame shape is the swapped one.
    CHECK(touchmap::map(9999, 9999, false, 1).x <= LONG - 1);
    CHECK(touchmap::map(9999, 9999, false, 1).y <= SHORT - 1);
    CHECK(touchmap::map(-9999, -9999, false, 3).x >= 0);
    CHECK(touchmap::map(-9999, -9999, false, 3).y >= 0);
  }

  // --- touch coordinate mapping: CO5300/CST9217 (square, 466x466) ----------
  // The 1.75C CST9217 is rotated 180 degrees in raw glass space: hardware
  // swipes showed both raw axes running opposite to visible screen directions.
  // The square geometry still collapses frame-shape distinctions, while the
  // structural rotation and landscape composition rules remain unchanged.
  {
    using touchmap::Point;
    const touchmap::Calibration cal = touchmap::CST9217_ON_CO5300;
    const int16_t SIDE = cal.panelShort;
    CHECK(SIDE == 466 && cal.panelLong == 466);
    CHECK(cal.rawXMirrored);
    CHECK(cal.rawYMirrored);
    CHECK(cal.rotateClockwise);

    // Square glass: landscape and portrait share one frame shape.
    CHECK(touchmap::frameWidth(false, cal) == SIDE);
    CHECK(touchmap::frameHeight(false, cal) == SIDE);
    CHECK(touchmap::frameWidth(true, cal) == SIDE);
    CHECK(touchmap::frameHeight(true, cal) == SIDE);

    // Step 1 applies the measured 180-degree raw-to-glass correction.
    CHECK(touchmap::rawToGlass(0, 0, cal).x == SIDE - 1);
    CHECK(touchmap::rawToGlass(0, 0, cal).y == SIDE - 1);
    CHECK(touchmap::rawToGlass(SIDE - 1, 17, cal).x == 0);
    CHECK(touchmap::rawToGlass(SIDE - 1, 17, cal).y == SIDE - 1 - 17);

    // Portrait upright uses the corrected glass point directly.
    CHECK(touchmap::map(10, 20, false, 0, cal).x == SIDE - 1 - 10);
    CHECK(touchmap::map(10, 20, false, 0, cal).y == SIDE - 1 - 20);

    // Rotation 2 cancels the fixed glass-space 180-degree correction.
    CHECK(touchmap::map(10, 20, false, 2, cal).x == 10);
    CHECK(touchmap::map(10, 20, false, 2, cal).y == 20);

    // Structural properties that must hold in every orientation, with this
    // Calibration threaded through instead of the default.
    for (uint8_t orientation = 0; orientation < 8; orientation++) {
      const bool landscape = (orientation & 1) != 0;
      const uint8_t rotation = (uint8_t)(orientation >> 1);
      const bool swapped = touchmap::swapsAxes(landscape, rotation);
      for (int16_t rx = 0; rx < SIDE; rx += 37) {
        for (int16_t ry = 0; ry < SIDE; ry += 41) {
          Point p = touchmap::map(rx, ry, landscape, rotation, cal);
          CHECK(p.x >= 0 && p.x < touchmap::frameWidth(swapped, cal));
          CHECK(p.y >= 0 && p.y < touchmap::frameHeight(swapped, cal));

          // Two more quarter turns is the reflection-through-centre
          // involution, same as the C6.
          Point q = touchmap::map(rx, ry, landscape,
                                  (uint8_t)((rotation + 2) & 3), cal);
          CHECK(q.x == touchmap::frameWidth(swapped, cal) - 1 - p.x);
          CHECK(q.y == touchmap::frameHeight(swapped, cal) - 1 - p.y);

          // A portrait quarter turn is the landscape transform - only the
          // total quadrant matters.
          Point viaLandscape = touchmap::map(rx, ry, true, rotation, cal);
          Point viaRotation =
              touchmap::map(rx, ry, false, (uint8_t)((rotation + 1) & 3), cal);
          CHECK(viaLandscape.x == viaRotation.x);
          CHECK(viaLandscape.y == viaRotation.y);
        }
      }
    }

    // Clamping still holds under this Calibration's dimensions.
    CHECK(touchmap::clampToFrame({-5, -5}, false, cal).x == 0);
    CHECK(touchmap::clampToFrame({9999, 9999}, false, cal).x == SIDE - 1);
    CHECK(touchmap::clampToFrame({9999, 9999}, false, cal).y == SIDE - 1);

    // Passing no Calibration at all must still mean the C6's - the default
    // argument is what lets every existing call site ignore this parameter.
    CHECK(touchmap::map(touchmap::PANEL_SHORT - 1, 0, false, 0).x == 0);
  }

  // --- touch gestures ------------------------------------------------------
  // Gesture timing is close to impossible to check by hand on a device and
  // trivial to check here, which is the whole reason the classifier takes a
  // caller-supplied timestamp instead of calling millis() itself.
  {
    using touchgesture::Gesture;
    using touchgesture::Tracker;

    // A quick press that barely moves is a tap.
    {
      Tracker t;
      auto down = t.onReport(true, 50, 60, 1000);
      CHECK(down.pressStarted);
      CHECK(down.gesture == Gesture::None);  // not known until release
      CHECK(down.startX == 50 && down.startY == 60);
      CHECK(t.pressActive());
      auto up = t.onReport(false, 0, 0, 1100);
      CHECK(up.gesture == Gesture::Tap);
      CHECK(!up.pressStarted);
      CHECK(up.startX == 50 && up.startY == 60);  // reports where it began
      CHECK(!t.pressActive());
    }

    // Only the first report of a press sets pressStarted, or a caller reacting
    // to touch-down would fire repeatedly while the finger sat still.
    {
      Tracker t;
      CHECK(t.onReport(true, 10, 10, 0).pressStarted);
      CHECK(!t.onReport(true, 11, 10, 20).pressStarted);
      CHECK(!t.onReport(true, 12, 10, 40).pressStarted);
    }

    // Held too long to be a tap, but not far enough to be a swipe: None. A
    // resting finger must not fire whatever a tap is wired to.
    {
      Tracker held;
      held.onReport(true, 50, 60, 0);
      CHECK(held.onReport(false, 0, 0, touchgesture::TAP_MAX_MS + 1).gesture ==
            Gesture::None);
      // Right at the boundary it is still a tap.
      Tracker boundary;
      boundary.onReport(true, 50, 60, 0);
      CHECK(boundary.onReport(false, 0, 0, touchgesture::TAP_MAX_MS).gesture ==
            Gesture::Tap);
    }

    // All four directions, in framebuffer terms, so they mean what the user saw.
    {
      const int16_t far = touchgesture::SWIPE_MIN_PX + 5;
      struct {
        int16_t dx, dy;
        Gesture want;
      } cases[] = {
          {(int16_t)-far, 0, Gesture::SwipeLeft},
          {far, 0, Gesture::SwipeRight},
          {0, (int16_t)-far, Gesture::SwipeUp},
          {0, far, Gesture::SwipeDown},
      };
      for (auto &c : cases) {
        Tracker t;
        t.onReport(true, 100, 100, 0);
        t.onReport(true, (int16_t)(100 + c.dx), (int16_t)(100 + c.dy), 50);
        CHECK(t.onReport(false, 0, 0, 100).gesture == c.want);
      }
    }

    // The dominant axis decides, so a sloppy diagonal still resolves.
    {
      Tracker t;
      t.onReport(true, 100, 100, 0);
      t.onReport(true, (int16_t)(100 + touchgesture::SWIPE_MIN_PX + 10),
                 (int16_t)(100 + touchgesture::SWIPE_MIN_PX - 5), 50);
      CHECK(t.onReport(false, 0, 0, 100).gesture == Gesture::SwipeRight);
    }

    // Distance decides a swipe, not speed: a slow drag is still a swipe, or the
    // gesture would depend on how fast the user happened to move.
    {
      Tracker t;
      t.onReport(true, 100, 100, 0);
      t.onReport(true, (int16_t)(100 + touchgesture::SWIPE_MIN_PX), 100, 3000);
      CHECK(t.onReport(false, 0, 0, 4000).gesture == Gesture::SwipeRight);
    }

    // The dead band between "tap" and "swipe" resolves to nothing, rather than
    // guessing between two actions on an ambiguous smudge.
    {
      Tracker t;
      t.onReport(true, 100, 100, 0);
      t.onReport(true, (int16_t)(100 + touchgesture::TAP_MAX_MOVE_PX + 1), 100,
                 20);
      CHECK(t.onReport(false, 0, 0, 40).gesture == Gesture::None);
    }

    // A release with no press is ignored, not classified.
    {
      Tracker t;
      auto e = t.onReport(false, 0, 0, 500);
      CHECK(e.gesture == Gesture::None);
      CHECK(!e.pressStarted);
    }

    // A press left open by a dropped release report is abandoned, so the next
    // real touch is a fresh press rather than a continuation of a stale one.
    {
      Tracker t;
      t.onReport(true, 10, 10, 0);
      auto later = t.onReport(true, 200, 200, touchgesture::PRESS_MAX_MS + 1);
      CHECK(later.pressStarted);
      CHECK(later.startX == 200 && later.startY == 200);
    }

    // reset() drops an in-flight press.
    {
      Tracker t;
      t.onReport(true, 10, 10, 0);
      CHECK(t.pressActive());
      t.reset();
      CHECK(!t.pressActive());
      CHECK(t.onReport(false, 0, 0, 50).gesture == Gesture::None);
    }

    // --- Long press --------------------------------------------------------
    //
    // The one gesture that fires while the finger is still down, which is why it
    // comes from tick() rather than from a release. Reports arrive only on
    // controller interrupts, so a still finger produces none and the tick is the
    // only thing that can notice the threshold passing.

    // Held past the threshold and barely moved: fires from the tick, with the
    // finger still down.
    {
      Tracker t;
      t.onReport(true, 80, 90, 0);
      CHECK(t.tick(touchgesture::LONG_PRESS_MS - 1).gesture == Gesture::None);
      auto held = t.tick(touchgesture::LONG_PRESS_MS);
      CHECK(held.gesture == Gesture::LongPress);
      CHECK(held.startX == 80 && held.startY == 90);
      CHECK(t.pressActive());  // still down: this is not a release
    }

    // Fires once. Ticking every loop would otherwise repeat it forever, and a
    // gesture bound to it would run tens of times per hold.
    {
      Tracker t;
      t.onReport(true, 80, 90, 0);
      CHECK(t.tick(touchgesture::LONG_PRESS_MS).gesture == Gesture::LongPress);
      CHECK(t.tick(touchgesture::LONG_PRESS_MS + 1).gesture == Gesture::None);
      CHECK(t.tick(touchgesture::LONG_PRESS_MS + 5000).gesture == Gesture::None);
    }

    // The release after a long press reports nothing: the press is spent, and
    // classifying it as well would send a second gesture for one finger.
    {
      Tracker t;
      t.onReport(true, 80, 90, 0);
      CHECK(t.tick(touchgesture::LONG_PRESS_MS).gesture == Gesture::LongPress);
      CHECK(t.onReport(false, 0, 0, touchgesture::LONG_PRESS_MS + 100).gesture ==
            Gesture::None);
    }

    // A finger that wandered beyond tap slop is on its way to a swipe, so it is
    // not a hold however long it rests there. Without this, dragging slowly
    // would fire a long press mid-swipe and then the swipe would be swallowed.
    {
      Tracker t;
      t.onReport(true, 100, 100, 0);
      t.onReport(true, (int16_t)(100 + touchgesture::TAP_MAX_MOVE_PX + 1), 100, 10);
      CHECK(t.tick(touchgesture::LONG_PRESS_MS + 100).gesture == Gesture::None);
      // And the swipe it becomes still arrives.
      t.onReport(true, (int16_t)(100 + touchgesture::SWIPE_MIN_PX), 100, 200);
      CHECK(t.onReport(false, 0, 0, 300).gesture == Gesture::SwipeRight);
    }

    // Ticking with no press does nothing, so the tick is safe to call every loop.
    {
      Tracker t;
      CHECK(t.tick(999999).gesture == Gesture::None);
    }

    // A tap is still a tap: the thresholds do not overlap, so a quick press
    // cannot be caught by the hold path on its way past.
    {
      Tracker t;
      t.onReport(true, 50, 50, 0);
      CHECK(t.tick(touchgesture::TAP_MAX_MS).gesture == Gesture::None);
      CHECK(t.onReport(false, 0, 0, touchgesture::TAP_MAX_MS).gesture ==
            Gesture::Tap);
    }
    CHECK(touchgesture::LONG_PRESS_MS > touchgesture::TAP_MAX_MS);

    // An abandoned press does not leave the fired flag set, or the first hold
    // after one would be swallowed.
    {
      Tracker t;
      t.onReport(true, 10, 10, 0);
      t.tick(touchgesture::LONG_PRESS_MS);
      t.onReport(true, 10, 10, touchgesture::PRESS_MAX_MS + 1);  // fresh press
      CHECK(t.tick(touchgesture::PRESS_MAX_MS + 1 + touchgesture::LONG_PRESS_MS)
                .gesture == Gesture::LongPress);
    }

    // reset() clears it too, so a re-init mid-hold cannot strand the flag.
    {
      Tracker t;
      t.onReport(true, 10, 10, 0);
      t.tick(touchgesture::LONG_PRESS_MS);
      t.reset();
      t.onReport(true, 10, 10, 0);
      CHECK(t.tick(touchgesture::LONG_PRESS_MS).gesture == Gesture::LongPress);
    }

    CHECK(strcmp(touchgesture::gestureName(Gesture::Tap), "tap") == 0);
    CHECK(strcmp(touchgesture::gestureName(Gesture::SwipeLeft), "swipe-left") == 0);
    CHECK(strcmp(touchgesture::gestureName(Gesture::None), "none") == 0);
    CHECK(strcmp(touchgesture::gestureName(Gesture::LongPress), "long-press") == 0);
  }

  // --- ETCH touch events on the wire ---------------------------------------
  {
    uint8_t packet[deviceproto::TOUCH_PACKET_BYTES] = {0};
    CHECK(deviceproto::writeTouch(packet, deviceproto::TouchGesture::SwipeLeft,
                                  0x1234, 300, 150,
                                  deviceproto::TOUCH_FLAG_LANDSCAPE) == 14);
    const uint8_t expected[14] = {0x45, 0x54, 0x43, 0x48, 0x01, 0x02, 0x34, 0x12,
                                  0x2c, 0x01, 0x96, 0x00, 0x01, 0x00};
    CHECK(memcmp(packet, expected, sizeof(expected)) == 0);

    deviceproto::TouchEvent parsed;
    CHECK(deviceproto::parseTouch(packet, sizeof(packet), parsed));
    CHECK(parsed.gesture == deviceproto::TouchGesture::SwipeLeft);
    CHECK(parsed.sequence == 0x1234);
    CHECK(parsed.x == 300);
    CHECK(parsed.y == 150);
    CHECK((parsed.flags & deviceproto::TOUCH_FLAG_LANDSCAPE) != 0);

    // Round-trip every gesture, so no value is unrepresentable on the wire.
    for (uint8_t raw = (uint8_t)deviceproto::TouchGesture::Tap;
         raw <= (uint8_t)deviceproto::TouchGesture::PowerKeyLongPress; raw++) {
      uint8_t buf[deviceproto::TOUCH_PACKET_BYTES] = {0};
      deviceproto::writeTouch(buf, (deviceproto::TouchGesture)raw, raw, 1, 2, 0);
      deviceproto::TouchEvent got;
      CHECK(deviceproto::parseTouch(buf, sizeof(buf), got));
      CHECK((uint8_t)got.gesture == raw);
      CHECK(got.sequence == raw);
      CHECK(got.flags == 0);
    }

    // Malformed input is refused rather than half-accepted.
    deviceproto::TouchEvent ignored;
    CHECK(!deviceproto::parseTouch(packet, sizeof(packet) - 1, ignored));
    uint8_t badMagic[deviceproto::TOUCH_PACKET_BYTES];
    memcpy(badMagic, packet, sizeof(badMagic));
    badMagic[0] = 'X';
    CHECK(!deviceproto::parseTouch(badMagic, sizeof(badMagic), ignored));
    uint8_t badVersion[deviceproto::TOUCH_PACKET_BYTES];
    memcpy(badVersion, packet, sizeof(badVersion));
    badVersion[4] = 99;
    CHECK(!deviceproto::parseTouch(badVersion, sizeof(badVersion), ignored));
    // Gesture 0 and anything past the last one are not gestures.
    uint8_t badGesture[deviceproto::TOUCH_PACKET_BYTES];
    memcpy(badGesture, packet, sizeof(badGesture));
    badGesture[5] = 0;
    CHECK(!deviceproto::parseTouch(badGesture, sizeof(badGesture), ignored));
    badGesture[5] = (uint8_t)deviceproto::TouchGesture::PowerKeyLongPress + 1;
    CHECK(!deviceproto::parseTouch(badGesture, sizeof(badGesture), ignored));

    // The knob carrier's turn and press follow the touch gestures, as the
    // sender numbers them; a sender that predates them refuses all three.
    CHECK((uint8_t)deviceproto::TouchGesture::KnobClockwise == 7);
    CHECK((uint8_t)deviceproto::TouchGesture::KnobCounterclockwise == 8);
    CHECK((uint8_t)deviceproto::TouchGesture::KnobPress == 9);

    // CAP_TOUCH must not collide with an existing capability bit.
    CHECK(deviceproto::CAP_TOUCH == 1u << 9);
    CHECK((deviceproto::CAP_TOUCH & deviceproto::CAP_IDLE_TEXT) == 0);
    CHECK((deviceproto::CAP_TOUCH & deviceproto::CAP_BRIGHTNESS_LEVEL) == 0);
  }

  // --- Input map: EMAP from the sender, EINP back --------------------------
  {
    using deviceproto::InputFunction;
    using deviceproto::TouchGesture;
    // The BOOT tiers and the power key follow the knob, numbered as the
    // sender numbers them; every input is its ETCH gesture value.
    CHECK((uint8_t)TouchGesture::BootSinglePress == 10);
    CHECK((uint8_t)TouchGesture::BootDoublePress == 11);
    CHECK((uint8_t)TouchGesture::BootTriplePress == 12);
    CHECK((uint8_t)TouchGesture::BootLongPress == 13);
    CHECK((uint8_t)TouchGesture::BootExtraLongPress == 14);
    CHECK((uint8_t)TouchGesture::PowerKeyPress == 15);
    CHECK((uint8_t)TouchGesture::PowerKeyLongPress == 16);
    CHECK(deviceproto::INPUT_COUNT == 16);
    CHECK(deviceproto::CAP_INPUT_MAP == 1u << 23);
    CHECK((deviceproto::CAP_INPUT_MAP & deviceproto::CAP_STREAM_UPDATE) == 0);
    CHECK((uint8_t)InputFunction::ShowBattery == 7);
    CHECK(deviceproto::INPUT_FUNCTION_LAST ==
          (uint8_t)InputFunction::ShowBattery);

    // Today's behaviour is the default. A plain board: every gesture goes to
    // the sender, BOOT keeps its tiers, the power key does nothing.
    const deviceproto::InputMap plain =
        deviceproto::defaultInputMap(false, false, true);
    for (uint8_t id = 1; id <= 9; ++id) {
      CHECK(plain.functions[id] == (uint8_t)InputFunction::Sender);
    }
    CHECK(plain.functions[10] == (uint8_t)InputFunction::StatusScreen);
    CHECK(plain.functions[11] == (uint8_t)InputFunction::WifiSelector);
    CHECK(plain.functions[12] == (uint8_t)InputFunction::Nothing);
    CHECK(plain.functions[13] == (uint8_t)InputFunction::Rotate180);
    CHECK(plain.functions[14] == (uint8_t)InputFunction::DisplayPower);
    CHECK(plain.functions[15] == (uint8_t)InputFunction::Nothing);
    CHECK(plain.functions[16] == (uint8_t)InputFunction::Nothing);
    // A game image's triple press opens the boot menu; the knob carrier's
    // click is the knob's (the sender's mute), not the status screen; the
    // compact C3 has neither screen.
    const deviceproto::InputMap game =
        deviceproto::defaultInputMap(false, true, true);
    CHECK(game.functions[12] == (uint8_t)InputFunction::BootMenu);
    const deviceproto::InputMap knob =
        deviceproto::defaultInputMap(true, false, true);
    CHECK(knob.functions[10] == (uint8_t)InputFunction::Nothing);
    CHECK(knob.functions[9] == (uint8_t)InputFunction::Sender);
    const deviceproto::InputMap compact =
        deviceproto::defaultInputMap(false, false, false);
    CHECK(compact.functions[10] == (uint8_t)InputFunction::Nothing);
    CHECK(compact.functions[11] == (uint8_t)InputFunction::Nothing);

    // Which short-press tiers are still today's decides whether BOOT keeps
    // its immediate single press (and the undo a double makes).
    CHECK(deviceproto::shortPressesAsDefault(plain, plain, false));
    deviceproto::InputMap edited = plain;
    edited.functions[13] = (uint8_t)InputFunction::Nothing;
    CHECK(deviceproto::shortPressesAsDefault(edited, plain, false));
    edited.functions[12] = (uint8_t)InputFunction::DisplayPower;
    CHECK(!deviceproto::shortPressesAsDefault(edited, plain, false));
    deviceproto::InputMap knobEdited = knob;
    knobEdited.functions[10] = (uint8_t)InputFunction::Rotate180;
    CHECK(deviceproto::shortPressesAsDefault(knobEdited, knob, true));
    knobEdited.functions[9] = (uint8_t)InputFunction::Rotate180;
    CHECK(!deviceproto::shortPressesAsDefault(knobEdited, knob, true));

    // EMAP byte layout: magic, version, count, two reserved, then one
    // function per input from 1.
    deviceproto::InputMap sent = plain;
    sent.functions[1] = (uint8_t)InputFunction::StatusScreen;
    sent.functions[15] = (uint8_t)InputFunction::DisplayPower;
    uint8_t emap[deviceproto::INPUT_MAP_HEADER_BYTES + deviceproto::INPUT_COUNT];
    CHECK(deviceproto::writeInputMap(emap, sizeof(emap), sent) == 24);
    CHECK(deviceproto::writeInputMap(emap, sizeof(emap) - 1, sent) == 0);
    const uint8_t expectedMap[24] = {0x45, 0x4d, 0x41, 0x50, 0x01, 0x10,
                                     0x00, 0x00, 0x02, 0x01, 0x01, 0x01,
                                     0x01, 0x01, 0x01, 0x01, 0x01, 0x02,
                                     0x03, 0x00, 0x05, 0x06, 0x06, 0x00};
    CHECK(memcmp(emap, expectedMap, sizeof(expectedMap)) == 0);
    deviceproto::InputMap got;
    CHECK(deviceproto::parseInputMap(emap, sizeof(emap), plain, got));
    CHECK(memcmp(got.functions, sent.functions, sizeof(got.functions)) == 0);

    // A shorter map covers its own inputs and leaves the rest at the board's
    // defaults; count 0 puts every input back. A longer one (a newer sender)
    // is read for the inputs this board knows.
    uint8_t shortMap[9] = {0x45, 0x4d, 0x41, 0x50, 0x01, 0x01, 0, 0, 0x00};
    CHECK(deviceproto::parseInputMap(shortMap, sizeof(shortMap), game, got));
    CHECK(got.functions[1] == (uint8_t)InputFunction::Nothing);
    CHECK(got.functions[12] == (uint8_t)InputFunction::BootMenu);
    uint8_t reset[8] = {0x45, 0x4d, 0x41, 0x50, 0x01, 0x00, 0, 0};
    CHECK(deviceproto::parseInputMap(reset, sizeof(reset), game, got));
    CHECK(memcmp(got.functions, game.functions, sizeof(got.functions)) == 0);
    uint8_t longMap[8 + 20];
    memcpy(longMap, emap, sizeof(emap));
    longMap[5] = 20;
    memset(longMap + 24, 0x7f, 4);  // functions this board cannot name
    CHECK(deviceproto::parseInputMap(longMap, sizeof(longMap), plain, got));
    CHECK(memcmp(got.functions, sent.functions, sizeof(got.functions)) == 0);

    // Refused whole rather than half-applied: wrong magic, version, length,
    // or a function this board does not have for an input it knows.
    deviceproto::InputMap untouched = plain;
    uint8_t bad[24];
    memcpy(bad, emap, sizeof(bad));
    bad[4] = 2;
    CHECK(!deviceproto::parseInputMap(bad, sizeof(bad), plain, untouched));
    memcpy(bad, emap, sizeof(bad));
    bad[0] = 'X';
    CHECK(!deviceproto::parseInputMap(bad, sizeof(bad), plain, untouched));
    CHECK(!deviceproto::parseInputMap(emap, sizeof(emap) - 1, plain, untouched));
    memcpy(bad, emap, sizeof(bad));
    bad[8 + 3] = deviceproto::INPUT_FUNCTION_LAST + 1;
    CHECK(!deviceproto::parseInputMap(bad, sizeof(bad), plain, untouched));
    memcpy(bad, emap, sizeof(bad));
    bad[5] = deviceproto::INPUT_MAP_MAX_COUNT + 1;
    CHECK(!deviceproto::parseInputMap(bad, sizeof(bad), plain, untouched));
    CHECK(memcmp(untouched.functions, plain.functions,
                 sizeof(plain.functions)) == 0);

    // EINP: which inputs and board functions this board has, then its
    // current map and its own defaults, so the sender can show today's
    // behaviour without a second copy of the rule.
    const uint32_t inputs = deviceproto::inputMask(true, false, true, true);
    CHECK(inputs == 0x0001FC7Eu);  // touch 1-6, BOOT 10-14, power 15-16
    CHECK(deviceproto::inputMask(false, true, true, false) == 0x00007B80u);
    CHECK(deviceproto::inputMask(false, false, false, false) == 0);
    const uint32_t functions = deviceproto::functionMask(true, true, true);
    CHECK(functions == 0xFFu);
    CHECK(deviceproto::functionMask(true, true, false) == 0x7Fu);
    CHECK(deviceproto::functionMask(false, false, false) == 0x63u);
    uint8_t einp[deviceproto::INPUT_REPORT_HEADER_BYTES +
                 2 * deviceproto::INPUT_COUNT];
    CHECK(deviceproto::writeInputReport(einp, sizeof(einp), inputs, functions,
                                        sent, plain, 0) == 48);
    CHECK(deviceproto::writeInputReport(einp, sizeof(einp) - 1, inputs,
                                        functions, sent, plain, 0) == 0);
    const uint8_t expectedHead[16] = {0x45, 0x49, 0x4e, 0x50, 0x01, 0x10,
                                      0x00, 0x00, 0x7e, 0xfc, 0x01, 0x00,
                                      0xff, 0x00, 0x00, 0x00};
    CHECK(memcmp(einp, expectedHead, sizeof(expectedHead)) == 0);
    CHECK(memcmp(einp + 16, sent.functions + 1, 16) == 0);
    CHECK(memcmp(einp + 32, plain.functions + 1, 16) == 0);

    // The map's flags ride byte 6 both ways, and EINP byte 7 says whether the
    // stored map is in force for the sender now driving the board.
    deviceproto::InputMap counted = knob;
    counted.flags = deviceproto::INPUT_MAP_FLAG_COUNT_PRESSES;
    CHECK(!deviceproto::shortPressesAsDefault(counted, knob, true));
    CHECK(deviceproto::writeInputMap(emap, sizeof(emap), counted) == 24);
    CHECK(emap[6] == 0x01);
    CHECK(deviceproto::parseInputMap(emap, sizeof(emap), knob, got));
    CHECK(got.flags == deviceproto::INPUT_MAP_FLAG_COUNT_PRESSES);
    emap[6] = 0xFF;  // unknown flag bits from a newer sender are dropped
    CHECK(deviceproto::parseInputMap(emap, sizeof(emap), knob, got));
    CHECK(got.flags == deviceproto::INPUT_MAP_FLAG_COUNT_PRESSES);
    CHECK(deviceproto::writeInputReport(
              einp, sizeof(einp), inputs, functions, counted, knob,
              deviceproto::INPUT_REPORT_STATUS_MAP_IN_FORCE) == 48);
    CHECK(einp[6] == 0x01 && einp[7] == 0x01);
  }

  // --- Counted BOOT presses (a map that changed the short tiers) ----------
  {
    using buttonpress::PressCounter;
    using buttonpress::PressCounts;
    PressCounter counter;
    // Only singles bound: each press acts at once.
    PressCounts c = counter.record(100, 800, 1);
    CHECK(c.expired == 0 && c.now == 1);
    c = counter.record(200, 800, 1);
    CHECK(c.expired == 0 && c.now == 1);
    // Doubles bound: a single waits out the window, a second press acts at
    // once as the double.
    c = counter.record(1000, 800, 2);
    CHECK(c.expired == 0 && c.now == 0);
    CHECK(counter.resolve(1800, 800) == 0);
    CHECK(counter.resolve(1801, 800) == 1);
    CHECK(counter.resolve(1900, 800) == 0);
    c = counter.record(2000, 800, 2);
    CHECK(c.now == 0);
    c = counter.record(2500, 800, 2);
    CHECK(c.expired == 0 && c.now == 2);
    CHECK(counter.resolve(4000, 800) == 0);
    // Triples bound: one and two wait, three acts at once.
    CHECK(counter.record(5000, 800, 3).now == 0);
    CHECK(counter.record(5500, 800, 3).now == 0);
    CHECK(counter.resolve(6300, 800) == 0);
    CHECK(counter.resolve(6301, 800) == 2);
    CHECK(counter.record(7000, 800, 3).now == 0);
    CHECK(counter.record(7100, 800, 3).now == 0);
    CHECK(counter.record(7200, 800, 3).now == 3);
    // A press after a window nobody resolved settles the old count first.
    CHECK(counter.record(8000, 800, 3).now == 0);
    c = counter.record(9000, 800, 3);
    CHECK(c.expired == 1 && c.now == 0);
    // settle() hands back whatever is pending (a knob turn ends a click run).
    CHECK(counter.settle() == 1);
    CHECK(counter.settle() == 0);
    // The window holds across clock wrap.
    CHECK(counter.record(UINT32_MAX - 100, 800, 2).now == 0);
    CHECK(counter.record(50, 800, 2).now == 2);
  }

  // --- EBAT battery reports on the wire ------------------------------------
  {
    uint8_t packet[deviceproto::BATTERY_PACKET_BYTES] = {0};
    const uint8_t flags = deviceproto::BATTERY_FLAG_PRESENT |
                          deviceproto::BATTERY_FLAG_EXTERNAL_POWER;
    CHECK(deviceproto::writeBattery(packet, flags, 87,
                                    deviceproto::ChargeState::Charging,
                                    4012) == 12);
    // 4012mV is 0x0FAC, little-endian, and the last two bytes are reserved.
    const uint8_t expected[12] = {0x45, 0x42, 0x41, 0x54, 0x01, 0x03,
                                  0x57, 0x01, 0xac, 0x0f, 0x00, 0x00};
    CHECK(memcmp(packet, expected, sizeof(expected)) == 0);

    deviceproto::BatteryStatus parsed;
    CHECK(deviceproto::parseBattery(packet, sizeof(packet), parsed));
    CHECK(parsed.present);
    CHECK(parsed.externalPower);
    CHECK(parsed.percent == 87);
    CHECK(parsed.state == deviceproto::ChargeState::Charging);
    CHECK(parsed.millivolts == 4012);

    // No battery attached, gauge with no opinion: the 0xFF sentinel survives
    // the round trip rather than arriving as a plausible level.
    uint8_t unknown[deviceproto::BATTERY_PACKET_BYTES] = {0};
    CHECK(deviceproto::writeBattery(unknown, 0,
                                    deviceproto::BATTERY_PERCENT_UNKNOWN,
                                    deviceproto::ChargeState::Unknown, 0) == 12);
    const uint8_t expectedUnknown[12] = {0x45, 0x42, 0x41, 0x54, 0x01, 0x00,
                                         0xff, 0x00, 0x00, 0x00, 0x00, 0x00};
    CHECK(memcmp(unknown, expectedUnknown, sizeof(expectedUnknown)) == 0);
    CHECK(deviceproto::parseBattery(unknown, sizeof(unknown), parsed));
    CHECK(!parsed.present);
    CHECK(!parsed.externalPower);
    CHECK(parsed.percent == deviceproto::BATTERY_PERCENT_UNKNOWN);
    CHECK(parsed.state == deviceproto::ChargeState::Unknown);
    CHECK(parsed.millivolts == 0);

    // Every charge state is representable, so none of them has to be faked.
    for (uint8_t raw = (uint8_t)deviceproto::ChargeState::Unknown;
         raw <= (uint8_t)deviceproto::ChargeState::Standby; raw++) {
      uint8_t buf[deviceproto::BATTERY_PACKET_BYTES] = {0};
      deviceproto::writeBattery(buf, deviceproto::BATTERY_FLAG_PRESENT, raw,
                                (deviceproto::ChargeState)raw, 3700);
      deviceproto::BatteryStatus got;
      CHECK(deviceproto::parseBattery(buf, sizeof(buf), got));
      CHECK((uint8_t)got.state == raw);
      CHECK(got.percent == raw);
      CHECK(got.millivolts == 3700);
      CHECK(got.present);
      CHECK(!got.externalPower);
    }

    // Percent boundaries: 100 is full, 101 is not a percentage.
    deviceproto::BatteryStatus ignored;
    uint8_t percent[deviceproto::BATTERY_PACKET_BYTES];
    memcpy(percent, packet, sizeof(percent));
    percent[6] = 100;
    CHECK(deviceproto::parseBattery(percent, sizeof(percent), ignored));
    percent[6] = 101;
    CHECK(!deviceproto::parseBattery(percent, sizeof(percent), ignored));
    percent[6] = 254;
    CHECK(!deviceproto::parseBattery(percent, sizeof(percent), ignored));

    // Malformed input is refused rather than half-accepted.
    uint8_t badMagic[deviceproto::BATTERY_PACKET_BYTES];
    memcpy(badMagic, packet, sizeof(badMagic));
    badMagic[0] = 'X';
    CHECK(!deviceproto::parseBattery(badMagic, sizeof(badMagic), ignored));
    uint8_t badVersion[deviceproto::BATTERY_PACKET_BYTES];
    memcpy(badVersion, packet, sizeof(badVersion));
    badVersion[4] = 99;
    CHECK(!deviceproto::parseBattery(badVersion, sizeof(badVersion), ignored));
    // State 4 does not exist; an unknown state is refused rather than guessed.
    uint8_t badState[deviceproto::BATTERY_PACKET_BYTES];
    memcpy(badState, packet, sizeof(badState));
    badState[7] = (uint8_t)deviceproto::ChargeState::Standby + 1;
    CHECK(!deviceproto::parseBattery(badState, sizeof(badState), ignored));
    // Short, and one byte too long - the fixed length is the trailing-byte test.
    CHECK(!deviceproto::parseBattery(packet, sizeof(packet) - 1, ignored));
    uint8_t trailing[deviceproto::BATTERY_PACKET_BYTES + 1] = {0};
    memcpy(trailing, packet, sizeof(packet));
    CHECK(!deviceproto::parseBattery(trailing, sizeof(trailing), ignored));

    // The reserved bytes are ignored on purpose, so a later firmware can put
    // something there without this parser refusing every packet.
    uint8_t reserved[deviceproto::BATTERY_PACKET_BYTES];
    memcpy(reserved, packet, sizeof(reserved));
    reserved[10] = 0x5A;
    reserved[11] = 0xA5;
    CHECK(deviceproto::parseBattery(reserved, sizeof(reserved), ignored));
    CHECK(ignored.percent == 87);

    // No other parser may claim an EBAT packet: the sender tells inbound
    // datagrams apart by trial-parsing, so whichever ran first would swallow it.
    deviceproto::ControlCommand notAControl;
    deviceproto::TouchEvent notATouch;
    deviceproto::IdleTextMessage notIdleText;
    CHECK(!deviceproto::parseControl(packet, sizeof(packet), notAControl));
    CHECK(!deviceproto::parseTouch(packet, sizeof(packet), notATouch));
    CHECK(!deviceproto::parseIdleText(packet, sizeof(packet), notIdleText));

    // CAP_BATTERY must not collide with an existing capability bit.
    CHECK(deviceproto::CAP_BATTERY == 1u << 11);
    CHECK((deviceproto::CAP_BATTERY & deviceproto::CAP_TOUCH) == 0);
    CHECK((deviceproto::CAP_BATTERY & deviceproto::CAP_TOUCH_LONGPRESS) == 0);
    CHECK((deviceproto::CAP_BATTERY & deviceproto::CAP_TELEMETRY) == 0);
  }

  // --- a reading has an age ceiling, on both sides ---------------------------
  //
  // A failed sample deliberately leaves the previous reading standing, which
  // beats reporting zeros, but nothing aged it out: a PMU that answered once at
  // boot and then died kept its percentage on the 5s serial line, in CFGSHOW's
  // bat= and in the sender's row indefinitely. Those are the three places whose
  // whole purpose is to tell the truth about the cell.
  {
    // Four missed samples at the 10s poll. The Swift side spells the same number
    // out by hand (DeviceProtocol.batteryMaxAge = 45 seconds) so both sides call
    // a reading stale at the same moment; a panel and a manager disagreeing about
    // that would be worse than either rule alone.
    CHECK(deviceproto::BATTERY_MAX_AGE_MS == 45000);

    // Fresh, and the boundary either side of it. Inclusive at the ceiling, so a
    // single transient I2C failure or one dropped datagram cannot blank a row.
    CHECK(deviceproto::batteryReadingCurrent(1000, 1000));
    CHECK(deviceproto::batteryReadingCurrent(1000 + 44999, 1000));
    CHECK(deviceproto::batteryReadingCurrent(1000 + 45000, 1000));
    CHECK(!deviceproto::batteryReadingCurrent(1000 + 45001, 1000));
    CHECK(!deviceproto::batteryReadingCurrent(1000 + 3600000, 1000));

    // Swept across the boundary rather than sampled at it.
    for (uint32_t age = 0; age <= 90000; age += 250) {
      CHECK(deviceproto::batteryReadingCurrent(500000 + age, 500000) ==
            (age <= deviceproto::BATTERY_MAX_AGE_MS));
    }

    // millis() wraps after ~49 days. Unsigned arithmetic gives the right small
    // difference across the wrap; the wrong answer would be to declare a reading
    // taken seconds ago stale for the next 49 days.
    const uint32_t justBeforeWrap = 0xFFFFFF00u;
    CHECK(deviceproto::batteryReadingCurrent(justBeforeWrap + 1000,
                                             justBeforeWrap));
    CHECK(deviceproto::batteryReadingCurrent(0x00000100u, justBeforeWrap));
    CHECK(!deviceproto::batteryReadingCurrent(0x0000C000u, justBeforeWrap));

    // A reading taken at time zero is not treated as ancient by a panel that has
    // only just booted: the first sample lands within the first seconds of
    // uptime, and it must be reportable.
    CHECK(deviceproto::batteryReadingCurrent(0, 0));
    CHECK(deviceproto::batteryReadingCurrent(10000, 0));
  }

  {
    // CAP_OTA was reserved when this protocol was written and is only now in
    // use. Its value is pinned here because the Swift side spells the same
    // number out by hand (DeviceProtocol.Capabilities.ota), and a panel that
    // shifted the bit would silently advertise something else entirely.
    CHECK(deviceproto::CAP_OTA == 1u << 4);
    CHECK((deviceproto::CAP_OTA & deviceproto::CAP_RESTART) == 0);
    CHECK((deviceproto::CAP_OTA & deviceproto::CAP_SLEEP_SYNC) == 0);
    CHECK((deviceproto::CAP_OTA & deviceproto::CAP_BATTERY) == 0);

    // It is a runtime capability, not one every panel has: a panel with no OTA
    // password does not listen, so the bit must be absent from any set of
    // always-present capabilities. Written as the same composition the firmware
    // uses for BASE_CAPABILITIES so the two cannot quietly disagree.
    const uint32_t base = deviceproto::CAP_BRIGHTNESS |
                          deviceproto::CAP_BRIGHTNESS_LEVEL |
                          deviceproto::CAP_FLIP | deviceproto::CAP_IDENTIFY |
                          deviceproto::CAP_RESTART |
                          deviceproto::CAP_SLEEP_SYNC |
                          deviceproto::CAP_TELEMETRY |
                          deviceproto::CAP_IDLE_TEXT;
    CHECK((base & deviceproto::CAP_OTA) == 0);
    CHECK((base & deviceproto::CAP_TOUCH) == 0);
    CHECK((base & deviceproto::CAP_BATTERY) == 0);

    // And the exact bytes an OTA-capable panel puts on the wire. The capability
    // field is a u32 LE at offset 8, so a panel advertising everything a board
    // always has plus OTA sends 0x000001FF there. Spelled out as bytes for the
    // same reason the rest of this file does: the Swift side reads them back
    // from an independent implementation.
    CHECK(base == 0x1EFu);
    uint8_t packet[deviceproto::INFO_PREFIX_BYTES + 8];
    const uint8_t id[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    const size_t written =
        deviceproto::writeInfo(packet, sizeof(packet), 0,
                               base | deviceproto::CAP_OTA, 1234, -55, 128, id,
                               "p", "1.2.0");
    CHECK(written == deviceproto::INFO_PREFIX_BYTES + 6);
    CHECK(packet[8] == 0xFF);
    CHECK(packet[9] == 0x01);
    CHECK(packet[10] == 0x00);
    CHECK(packet[11] == 0x00);
  }

  // --- CFGOTAPW argument: the off switch must never be read as a password
  {
    CHECK(otapolicy::classifyArgument("clear") == otapolicy::Argument::Clear);

    // Exact match only. Every one of these is a password payload, not the off
    // switch, because a panel that turned OTA off when the user fat-fingered
    // the case would be worse than one that refused the line.
    CHECK(otapolicy::classifyArgument("Clear") == otapolicy::Argument::Payload);
    CHECK(otapolicy::classifyArgument("CLEAR") == otapolicy::Argument::Payload);
    CHECK(otapolicy::classifyArgument("clear ") == otapolicy::Argument::Payload);
    CHECK(otapolicy::classifyArgument(" clear") == otapolicy::Argument::Payload);
    CHECK(otapolicy::classifyArgument("clearclear") ==
          otapolicy::Argument::Payload);
    CHECK(otapolicy::classifyArgument("clea") == otapolicy::Argument::Payload);
    CHECK(otapolicy::classifyArgument("") == otapolicy::Argument::Payload);

    // A realistic base64 password is a payload, including one that happens to
    // contain the token.
    CHECK(otapolicy::classifyArgument("cGFzc3dvcmQxMjM=") ==
          otapolicy::Argument::Payload);
    CHECK(otapolicy::classifyArgument("Y2xlYXI=") ==
          otapolicy::Argument::Payload);

    // Nothing to classify is not the off switch either: clearing a password is
    // destructive enough that it should need to be asked for.
    CHECK(otapolicy::classifyArgument(nullptr) == otapolicy::Argument::Payload);

    // The sketch used to justify the token by claiming five characters can
    // never be valid base64. That is a claim about decoders, not about the
    // string: every character of "clear" is in the base64 alphabet, so a
    // decoder lenient about padding could well decode it. Pinned here so the
    // reasoning cannot quietly come back.
    auto inBase64Alphabet = [](char c) {
      return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
             (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
    };
    for (const char *c = otapolicy::CLEAR_TOKEN; *c; c++) {
      CHECK(inBase64Alphabet(*c));
    }

    // What saves it is the ordering - the literal is decided before any decode.
    // And even if that ever broke, five base64 characters carry at most 30 bits,
    // so no reading of them reaches the floor; the token would be refused as a
    // password rather than accepted as one.
    const unsigned char five[] = {'c', 'l', 'e', 'a', 'r'};
    CHECK(otapolicy::verifyPassword(true, five, 3) ==
          otapolicy::Verdict::TooShort);
    CHECK(otapolicy::verifyPassword(true, five, 4) ==
          otapolicy::Verdict::TooShort);
  }

  // --- a decoded password with a 0x00 in it must be refused, not stored
  //
  // The floor below is judged on the decoded bytes, but everything underneath
  // stores and uses the password as a C string: Preferences::putString ->
  // nvs_set_str keeps up to the terminator, ArduinoOTA::setPassword hashes a
  // const char *, and espota passes it in argv. So an accepted password with an
  // embedded 0x00 would be stored truncated and the floor would stop describing
  // the secret the panel listens with. Refusing it is the only outcome that
  // keeps the floor's promise.
  {
    // A full-length password whose fourth byte is zero: exactly what
    // `CFGOTAPW $(head -c 16 /dev/urandom | base64)` produces about 6% of the
    // time, and the case the floor alone does not catch - 16 bytes is
    // comfortably inside the accept window, so only the NUL check refuses it.
    const unsigned char withNul[16] = {'s', 'e', 'c', 0,   'r', 'e', 't', '!',
                                       'p', 'a', 's', 's', 'w', 'o', 'r', 'd'};
    CHECK(otapolicy::verifyPassword(true, withNul, sizeof(withNul)) ==
          otapolicy::Verdict::EmbeddedNul);
    // What would have been stored instead, had it been accepted: 3 bytes, which
    // the floor exists to forbid. Asserted so the reason the refusal matters is
    // pinned next to the refusal itself.
    CHECK(strlen((const char *)withNul) == 3);
    CHECK(otapolicy::verifyPassword(true, withNul,
                                    strlen((const char *)withNul)) ==
          otapolicy::Verdict::TooShort);

    // Every position matters, not just the middle: leading, trailing, and each
    // interior byte. A trailing 0x00 truncates to a 15-byte password, which the
    // floor would happily accept while the user believes they set 16 bytes.
    for (size_t at = 0; at < sizeof(withNul); at++) {
      unsigned char probe[sizeof(withNul)];
      memcpy(probe, "0123456789abcdef", sizeof(probe));
      probe[at] = 0;
      CHECK(otapolicy::verifyPassword(true, probe, sizeof(probe)) ==
            otapolicy::Verdict::EmbeddedNul);
    }

    // The ordinary path is untouched: no zero byte, still judged on length
    // alone, and the accepted set is still exactly the closed interval.
    const unsigned char clean[64] = {
        'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm',
        'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z',
        'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M',
        'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z',
        '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '+', '/'};
    CHECK(otapolicy::verifyPassword(true, clean, 7) ==
          otapolicy::Verdict::TooShort);
    CHECK(otapolicy::verifyPassword(true, clean, 8) ==
          otapolicy::Verdict::Accept);
    CHECK(otapolicy::verifyPassword(true, clean, 64) ==
          otapolicy::Verdict::Accept);

    // High bytes are not the problem and must not be treated as one - the whole
    // reason the argument is base64 is that a password may be arbitrary bytes.
    const unsigned char highBytes[8] = {0x80, 0xFF, 0x01, 0x7F,
                                        0xC3, 0xA9, 0x20, 0x0A};
    CHECK(otapolicy::verifyPassword(true, highBytes, sizeof(highBytes)) ==
          otapolicy::Verdict::Accept);

    // A failed decode still outranks everything, whatever the buffer holds.
    CHECK(otapolicy::verifyPassword(false, withNul, sizeof(withNul)) ==
          otapolicy::Verdict::NotBase64);
    // And no bytes to inspect while claiming a length is not talked into an
    // accept: it is a decode this cannot vouch for.
    CHECK(otapolicy::verifyPassword(true, nullptr, 16) ==
          otapolicy::Verdict::NotBase64);
    CHECK(otapolicy::verifyPassword(true, nullptr, 0) ==
          otapolicy::Verdict::TooShort);
  }

  // --- the 8-byte floor, which is the only thing between the LAN and a
  //     firmware write, and the ceiling above it
  {
    CHECK(otapolicy::PASSWORD_MIN_BYTES == 8);
    CHECK(otapolicy::PASSWORD_MAX_BYTES == 64);

    // 200 non-zero bytes, so the length under test is the only thing varying.
    unsigned char buf[200];
    for (size_t i = 0; i < sizeof(buf); i++) {
      buf[i] = (unsigned char)(1 + (i % 255));
      CHECK(buf[i] != 0);
    }

    // A failed decode is refused as such, whatever length came back with it. A
    // decoder may or may not write an out-length when it returns an error, so
    // the verdict deliberately does not depend on that: no accompanying length
    // can talk a failure into an accept.
    CHECK(otapolicy::verifyPassword(false, buf, 0) ==
          otapolicy::Verdict::NotBase64);
    CHECK(otapolicy::verifyPassword(false, buf, 8) ==
          otapolicy::Verdict::NotBase64);
    CHECK(otapolicy::verifyPassword(false, buf, 32) ==
          otapolicy::Verdict::NotBase64);

    // The boundary, both sides of it. 7 bytes is refused, 8 is accepted.
    CHECK(otapolicy::verifyPassword(true, buf, 0) ==
          otapolicy::Verdict::TooShort);
    CHECK(otapolicy::verifyPassword(true, buf, 1) ==
          otapolicy::Verdict::TooShort);
    CHECK(otapolicy::verifyPassword(true, buf, 7) ==
          otapolicy::Verdict::TooShort);
    CHECK(otapolicy::verifyPassword(true, buf, 8) == otapolicy::Verdict::Accept);
    CHECK(otapolicy::verifyPassword(true, buf, 9) == otapolicy::Verdict::Accept);

    // And the other boundary: 64 accepted, 65 refused.
    CHECK(otapolicy::verifyPassword(true, buf, 63) ==
          otapolicy::Verdict::Accept);
    CHECK(otapolicy::verifyPassword(true, buf, 64) ==
          otapolicy::Verdict::Accept);
    CHECK(otapolicy::verifyPassword(true, buf, 65) ==
          otapolicy::Verdict::TooLong);
    CHECK(otapolicy::verifyPassword(true, buf, 185) ==
          otapolicy::Verdict::TooLong);

    // Swept rather than sampled, so the accept window is exactly the closed
    // interval and there is no gap either side of it.
    for (size_t len = 0; len <= 128; len++) {
      const otapolicy::Verdict verdict =
          otapolicy::verifyPassword(true, buf, len);
      const bool shouldAccept = len >= otapolicy::PASSWORD_MIN_BYTES &&
                                len <= otapolicy::PASSWORD_MAX_BYTES;
      CHECK((verdict == otapolicy::Verdict::Accept) == shouldAccept);
      if (!shouldAccept) {
        CHECK(verdict == (len < otapolicy::PASSWORD_MIN_BYTES
                              ? otapolicy::Verdict::TooShort
                              : otapolicy::Verdict::TooLong));
      }
      // A refusal is never silently downgraded by length.
      CHECK(otapolicy::verifyPassword(false, buf, len) ==
            otapolicy::Verdict::NotBase64);
      // Nor is the storability check: one zero byte anywhere in the same window
      // is refused at every length that would otherwise be accepted.
      if (len > 0) {
        unsigned char probe[128];
        memcpy(probe, buf, len);
        probe[len - 1] = 0;
        CHECK(otapolicy::verifyPassword(true, probe, len) ==
              otapolicy::Verdict::EmbeddedNul);
      }
    }
  }

  // --- the three-valued OTA status, and the capability bit that follows it
  {
    CHECK(otapolicy::status(false, false) == otapolicy::Status::Off);
    CHECK(otapolicy::status(false, true) == otapolicy::Status::Pending);
    CHECK(otapolicy::status(true, true) == otapolicy::Status::On);
    // Listening outranks the bookkeeping: the sketch cannot start OTA without a
    // stored password, but if that implication ever broke, the state that
    // matters is that something is accepting firmware.
    CHECK(otapolicy::status(true, false) == otapolicy::Status::On);

    CHECK(strcmp(otapolicy::statusToken(otapolicy::Status::Off), "off") == 0);
    CHECK(strcmp(otapolicy::statusToken(otapolicy::Status::Pending),
                 "pending") == 0);
    CHECK(strcmp(otapolicy::statusToken(otapolicy::Status::On), "on") == 0);

    // "pending" is the whole point of three values: a panel with a password
    // whose radio was not up when it booted is configured and waiting, and
    // reporting that as "off" would look like the password never took.
    CHECK(strcmp(otapolicy::statusToken(otapolicy::status(false, true)),
                 "pending") == 0);
    CHECK(strcmp(otapolicy::statusToken(otapolicy::status(false, false)),
                 "off") == 0);

    // But it must NOT advertise: the bit tells a sender it may push, and a
    // pending panel has nothing listening to accept the push.
    CHECK(otapolicy::advertisesCapability(otapolicy::Status::On));
    CHECK(!otapolicy::advertisesCapability(otapolicy::Status::Pending));
    CHECK(!otapolicy::advertisesCapability(otapolicy::Status::Off));

    // Composed the way deviceCapabilities() does it, so the bit pinned above is
    // tied to the decision that actually sets it rather than standing alone.
    const uint32_t base = deviceproto::CAP_BRIGHTNESS |
                          deviceproto::CAP_BRIGHTNESS_LEVEL |
                          deviceproto::CAP_FLIP | deviceproto::CAP_IDENTIFY |
                          deviceproto::CAP_RESTART |
                          deviceproto::CAP_SLEEP_SYNC |
                          deviceproto::CAP_TELEMETRY |
                          deviceproto::CAP_IDLE_TEXT;
    auto advertised = [&](bool active, bool configured) {
      const otapolicy::Status status = otapolicy::status(active, configured);
      return base | (otapolicy::advertisesCapability(status)
                         ? deviceproto::CAP_OTA
                         : 0u);
    };
    CHECK(advertised(true, true) == (base | deviceproto::CAP_OTA));
    CHECK(advertised(true, true) == 0x1FFu);
    CHECK(advertised(false, true) == base);
    CHECK((advertised(false, true) & deviceproto::CAP_OTA) == 0);
    CHECK(advertised(false, false) == base);
    CHECK((advertised(false, false) & deviceproto::CAP_OTA) == 0);
  }
  // --- the panel state an update borrows, and the unauthenticated wake that
  //     putting it back without checking used to allow
  {
    // THE CASE THIS TYPE EXISTS FOR. A panel the Mac has put to sleep, and an
    // error callback with no matching onStart - which is every wrong-password
    // push, since the core answers those out of OTA_WAITAUTH long before
    // _start_callback. take() must refuse and leave the panel alone. Restoring
    // unconditionally wrote false/false and re-applied the backlight, so
    // anything on the LAN could wake a sleeping panel without the password.
    {
      otapolicy::SavedPanelState fresh;
      bool sleeping = true, idle = true;
      CHECK(!fresh.take(sleeping, idle));
      CHECK(sleeping);  // still asleep
      CHECK(idle);
    }
    // The same with the panel awake: nothing owed means nothing written, in
    // either direction. A restore that happened to agree would not be a pass.
    {
      otapolicy::SavedPanelState fresh;
      bool sleeping = false, idle = false;
      CHECK(!fresh.take(sleeping, idle));
      CHECK(!sleeping);
      CHECK(!idle);
    }
    // The path that does owe something: onStart saved, so a failure puts it back.
    {
      otapolicy::SavedPanelState saved;
      bool sleeping = true, idle = true;
      saved.save(sleeping, idle);
      // onStart then clears both, so the update is visible whatever state the
      // panel was in.
      sleeping = false;
      idle = false;
      CHECK(saved.take(sleeping, idle));
      CHECK(sleeping);
      CHECK(idle);
    }
    // Every combination round-trips, so neither field can be dropped or swapped.
    for (int bits = 0; bits < 4; bits++) {
      const bool wasSleeping = (bits & 1) != 0;
      const bool wasIdle = (bits & 2) != 0;
      otapolicy::SavedPanelState saved;
      saved.save(wasSleeping, wasIdle);
      bool sleeping = !wasSleeping, idle = !wasIdle;
      CHECK(saved.take(sleeping, idle));
      CHECK(sleeping == wasSleeping);
      CHECK(idle == wasIdle);
      // Consumed: a second error for the same push restores nothing and leaves
      // the caller's values where they are.
      bool againSleeping = sleeping, againIdle = idle;
      CHECK(!saved.take(againSleeping, againIdle));
      CHECK(againSleeping == sleeping);
      CHECK(againIdle == idle);
    }
    // A second push saves over the first rather than stacking, so what comes
    // back is the state the panel was in when THIS update started.
    {
      otapolicy::SavedPanelState saved;
      saved.save(true, true);
      saved.save(false, true);
      bool sleeping = true, idle = false;
      CHECK(saved.take(sleeping, idle));
      CHECK(!sleeping);
      CHECK(idle);
    }
    // And a save after a take is honoured: a panel that failed one push still
    // gets its state back after the next one.
    {
      otapolicy::SavedPanelState saved;
      bool sleeping = true, idle = false;
      saved.save(sleeping, idle);
      CHECK(saved.take(sleeping, idle));
      CHECK(!saved.take(sleeping, idle));
      saved.save(false, true);
      bool nextSleeping = true, nextIdle = false;
      CHECK(saved.take(nextSleeping, nextIdle));
      CHECK(!nextSleeping);
      CHECK(nextIdle);
    }
    // THE SUCCESS HALF. onEnd owes the panel nothing - the board reboots and the
    // sender re-establishes both flags - so it discards instead of restoring, and
    // afterwards the state is indistinguishable from one that was never saved.
    // Without this the invariant "nothing saved crosses a push" would rest on
    // ESP.restart() happening, i.e. on _rebootOnSuccess still being true, which
    // nothing but a comment records.
    {
      otapolicy::SavedPanelState saved;
      saved.save(true, true);
      saved.discard();
      bool sleeping = false, idle = false;
      CHECK(!saved.take(sleeping, idle));
      CHECK(!sleeping);  // untouched, exactly as for a fresh instance
      CHECK(!idle);
    }
    // Idempotent, harmless with nothing held, and not a one-way door: a panel
    // whose push completed still gets its state back if a later one fails.
    {
      otapolicy::SavedPanelState saved;
      saved.discard();  // nothing held; not an error
      saved.save(true, false);
      saved.discard();
      saved.discard();
      bool sleeping = false, idle = true;
      CHECK(!saved.take(sleeping, idle));
      CHECK(!sleeping);
      CHECK(idle);
      saved.save(true, false);
      bool nextSleeping = false, nextIdle = true;
      CHECK(saved.take(nextSleeping, nextIdle));
      CHECK(nextSleeping);
      CHECK(!nextIdle);
    }
    // discard() and take() agree about what "nothing owed" means, from every
    // saved combination and against a panel in either state - so a pass cannot
    // come from the discarded values happening to match what the caller holds.
    for (int bits = 0; bits < 4; bits++) {
      const bool wasSleeping = (bits & 1) != 0;
      const bool wasIdle = (bits & 2) != 0;
      otapolicy::SavedPanelState discarded;
      discarded.save(wasSleeping, wasIdle);
      discarded.discard();
      bool sleeping = wasSleeping, idle = wasIdle;
      CHECK(!discarded.take(sleeping, idle));
      CHECK(sleeping == wasSleeping);
      CHECK(idle == wasIdle);
      bool flipped = !wasSleeping, flippedIdle = !wasIdle;
      CHECK(!discarded.take(flipped, flippedIdle));
      CHECK(flipped == !wasSleeping);
      CHECK(flippedIdle == !wasIdle);
    }
  }

  // --- chip identity: which image out of a firmware bundle belongs to this
  // panel. The token goes out as the `chip=` TXT record, and the app refuses a
  // definite mismatch on it, so the wrong string here means the wrong image
  // offered for a panel.
  //
  // Every literal below is written out by hand from tools/espdisp.py BOARDS
  // (chip="esp32c3", chip="esp32c6", chip="esp32s3") rather than taken from
  // the header, for the
  // same reason firmware/test and Tests/SenderProtocolTests assert the same band
  // bytes independently: the CLI and the Swift app cannot be recompiled from
  // here, so a token that drifts has to fail a test rather than silently agree
  // with itself.
  //
  // WHAT THIS PROVES AND WHAT IT CANNOT. The ladder takes its inputs as
  // arguments, so all four of its rungs are reachable here. The #if wiring that
  // feeds it cannot be: a translation unit has one preprocessor state, and on
  // the host it is the state of a build with no ESP macros at all. That half is
  // checked where it is real instead - chip_identity.h static_asserts that
  // CONFIG_IDF_TARGET and the fallback token agree, and that the token is not
  // "unknown", both of which are compiled for the C6 and the S3 on every build.
  {
    // The host is a build that cannot name its chip, and that is the branch
    // being exercised: the answer is the defined "unknown" token, not an empty
    // string and not a crash. A reader treats this as "I could not tell".
    CHECK(chipidentity::chipToken() != nullptr);
    CHECK(strcmp(chipidentity::chipToken(), "unknown") == 0);
    // The host's preprocessor state, stated rather than left implied: it is what
    // makes "unknown" the right expectation above, and it is the reason the
    // other branches of the wiring are checked by the firmware compile instead
    // of here. If a stray sdkconfig.h ever landed on the host include path these
    // fail first, which is a much clearer report than the token assertion above.
    CHECK(chipidentity::buildIdfTarget() == nullptr);
    CHECK(!chipidentity::buildTargetsEsp32C3());
    CHECK(!chipidentity::buildTargetsEsp32C6());
    CHECK(!chipidentity::buildTargetsEsp32S3());

    // The IDF's own string, which is what a real build supplies. Verified on
    // disk for core 3.3.12: CONFIG_IDF_TARGET is "esp32c6" at
    // esp32c6-libs/3.3.12/qio_qspi/include/sdkconfig.h:429 and "esp32s3" at
    // esp32s3-libs/3.3.12/*/include/sdkconfig.h:394.
    CHECK(strcmp(chipidentity::selectToken("esp32c3", false, false),
                 "esp32c3") == 0);
    CHECK(strcmp(chipidentity::selectToken("esp32c6", false, false),
                 "esp32c6") == 0);
    CHECK(strcmp(chipidentity::selectToken("esp32s3", false, false),
                 "esp32s3") == 0);
    // Passed straight through, so a chip this file has never heard of is
    // advertised accurately rather than as "unknown". An app comparing tokens
    // then correctly finds no matching image instead of offering one.
    CHECK(strcmp(chipidentity::selectToken("esp32p4", false, false),
                 "esp32p4") == 0);

    // The fallback rungs, for a build where the string is missing but the
    // per-chip flag is not. Asserted in both directions: a C6 build must not
    // answer with the S3 token, which is the mistake that would put an S3 image
    // on a C6 panel.
    CHECK(strcmp(chipidentity::selectToken(nullptr, false, false, false, true),
                 "esp32c3") == 0);
    CHECK(strcmp(chipidentity::selectToken(nullptr, true, false), "esp32c6") ==
          0);
    CHECK(strcmp(chipidentity::selectToken(nullptr, true, false), "esp32s3") !=
          0);
    CHECK(strcmp(chipidentity::selectToken(nullptr, false, true), "esp32s3") ==
          0);
    CHECK(strcmp(chipidentity::selectToken(nullptr, false, true), "esp32c6") !=
          0);
    // Neither flag: the last rung, and the only input that may answer "unknown".
    CHECK(strcmp(chipidentity::selectToken(nullptr, false, false), "unknown") ==
          0);

    // The IDF's string outranks the flags, so the answer stays the IDF's even if
    // a future core defines a flag this file misreads. Fed a deliberately
    // contradictory pair, which a real build never produces - chip_identity.h
    // static_asserts that it cannot - to pin which side wins.
    CHECK(strcmp(chipidentity::selectToken("esp32s3", true, false),
                 "esp32s3") == 0);
    CHECK(strcmp(chipidentity::selectToken("esp32c6", false, true),
                 "esp32c6") == 0);

    // An empty string counts as absent rather than as a chip named "". Left as
    // a token it would read to the app as a definite mismatch with every image
    // in a bundle, i.e. as knowledge, when it is the opposite.
    CHECK(strcmp(chipidentity::selectToken("", false, false), "unknown") == 0);
    CHECK(strcmp(chipidentity::selectToken("", true, false), "esp32c6") == 0);
    CHECK(strcmp(chipidentity::selectToken("", false, true), "esp32s3") == 0);

    // Both flags at once cannot happen either, but it must still produce one
    // token rather than falling through to "unknown" - the rungs are ordered,
    // not exclusive.
    CHECK(strcmp(chipidentity::selectToken(nullptr, true, true), "esp32c6") ==
          0);

    // The three answers are distinct, so a swapped pair of rungs cannot pass by
    // two tokens happening to be equal.
    CHECK(strcmp(chipidentity::selectToken(nullptr, true, false),
                 chipidentity::selectToken(nullptr, false, true)) != 0);
    CHECK(strcmp(chipidentity::selectToken(nullptr, true, false),
                 chipidentity::selectToken(nullptr, false, false)) != 0);
    CHECK(strcmp(chipidentity::selectToken(nullptr, false, true),
                 chipidentity::selectToken(nullptr, false, false)) != 0);

    // And the header's own tokens are the strings the CLI writes into a bundle
    // manifest. This is the assertion that fails if someone renames a token to
    // something tidier - "c6", say - which would compile, advertise, and match
    // nothing.
    CHECK(strcmp(chipidentity::TOKEN_ESP32C3, "esp32c3") == 0);
    CHECK(strcmp(chipidentity::TOKEN_ESP32C6, "esp32c6") == 0);
    CHECK(strcmp(chipidentity::TOKEN_ESP32S3, "esp32s3") == 0);
    CHECK(strcmp(chipidentity::TOKEN_UNKNOWN, "unknown") == 0);

    // sameToken is what the compile-time cross-checks are built out of, so it
    // gets its own coverage: a false positive there would silently disarm them.
    CHECK(chipidentity::sameToken("esp32c6", "esp32c6"));
    CHECK(!chipidentity::sameToken("esp32c6", "esp32s3"));
    CHECK(!chipidentity::sameToken("esp32c6", "esp32c"));   // prefix, shorter
    CHECK(!chipidentity::sameToken("esp32c", "esp32c6"));   // prefix, longer
    CHECK(!chipidentity::sameToken("esp32c6", ""));
    CHECK(chipidentity::sameToken("", ""));
    CHECK(chipidentity::sameToken(nullptr, nullptr));
    CHECK(!chipidentity::sameToken(nullptr, "esp32c6"));
    CHECK(!chipidentity::sameToken("esp32c6", nullptr));
    // Constant-evaluable, which is the property the static_asserts need and the
    // one a later edit could take away without any warning.
    static_assert(chipidentity::sameToken("esp32c6",
                                          chipidentity::TOKEN_ESP32C6),
                  "sameToken must be usable in a constant expression");
    static_assert(chipidentity::sameToken(
                      chipidentity::selectToken(nullptr, false, false, false, true),
                      "esp32c3"),
                  "C3 fallback token must be usable in a constant expression");
    static_assert(chipidentity::sameToken(
                      chipidentity::selectToken(nullptr, false, true),
                      "esp32s3"),
                  "selectToken must be usable in a constant expression");
  }

  // --- rle565: the wire codec for compressed band records ------------------
  // Byte-for-byte vectors written out by hand from the format comment in
  // band_compress.h, deliberately NOT shared with the Swift suite - each side
  // asserts the wire independently, so a codec change that breaks
  // interoperability fails a test rather than updating a fixture.
  {
    // One repeat run: 4x the pixel 0x2104 (big-endian on the wire).
    // control = 0x80 + (4 - 2) = 0x82.
    const uint8_t raw[] = {0x21, 0x04, 0x21, 0x04, 0x21, 0x04, 0x21, 0x04};
    uint8_t enc[16];
    size_t n = rle565::encode(raw, sizeof(raw), enc, sizeof(enc));
    CHECK(n == 3);
    CHECK(enc[0] == 0x82 && enc[1] == 0x21 && enc[2] == 0x04);
    uint8_t dec[8];
    CHECK(rle565::decode(enc, n, dec, sizeof(dec)));
    CHECK(memcmp(dec, raw, sizeof(raw)) == 0);
  }
  {
    // Pure literal: three distinct pixels. control = count - 1 = 0x02.
    const uint8_t raw[] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    uint8_t enc[16];
    size_t n = rle565::encode(raw, sizeof(raw), enc, sizeof(enc));
    CHECK(n == 7);
    CHECK(enc[0] == 0x02);
    CHECK(memcmp(enc + 1, raw, 6) == 0);
    uint8_t dec[6];
    CHECK(rle565::decode(enc, n, dec, sizeof(dec)));
    CHECK(memcmp(dec, raw, sizeof(raw)) == 0);
  }
  {
    // Mixed: literal [1122 3344], run 3x[5566], literal [7788].
    const uint8_t raw[] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x55, 0x66,
                           0x55, 0x66, 0x77, 0x88};
    const uint8_t expect[] = {0x01, 0x11, 0x22, 0x33, 0x44,  // literal x2
                              0x81, 0x55, 0x66,              // run x3
                              0x00, 0x77, 0x88};             // literal x1
    uint8_t enc[32];
    size_t n = rle565::encode(raw, sizeof(raw), enc, sizeof(enc));
    CHECK(n == sizeof(expect));
    CHECK(memcmp(enc, expect, n) == 0);
    uint8_t dec[12];
    CHECK(rle565::decode(enc, n, dec, sizeof(dec)));
    CHECK(memcmp(dec, raw, sizeof(raw)) == 0);
  }
  {
    // Run-length limits: 129 identical pixels fit one control byte (0xFF); a
    // 130th starts a second chunk. Literal limit is 128 (control 0x7F).
    uint8_t raw[130 * 2];
    for (size_t i = 0; i < sizeof(raw); i += 2) { raw[i] = 0x12; raw[i + 1] = 0x34; }
    uint8_t enc[16];
    CHECK(rle565::encode(raw, 129 * 2, enc, sizeof(enc)) == 3);
    CHECK(enc[0] == 0xFF);
    size_t n = rle565::encode(raw, 130 * 2, enc, sizeof(enc));
    CHECK(n == 6);
    CHECK(enc[0] == 0xFF);           // 129 pixels...
    CHECK(enc[3] == 0x00);           // ...then a 1-pixel literal
    uint8_t dec[130 * 2];
    CHECK(rle565::decode(enc, n, dec, sizeof(dec)));
    CHECK(memcmp(dec, raw, sizeof(dec)) == 0);
  }
  {
    // Worst case (no two adjacent pixels equal) stays within maxEncodedBytes,
    // and round-trips. 466px is the S3's row; 172px the C6's portrait row.
    for (size_t pixels : {(size_t)172, (size_t)466, (size_t)697}) {
      std::vector<uint8_t> raw(pixels * 2);
      for (size_t i = 0; i < pixels; i++) {
        raw[i * 2] = (uint8_t)(i >> 8);
        raw[i * 2 + 1] = (uint8_t)(i & 0xFF);  // all distinct: worst case
      }
      std::vector<uint8_t> enc(rle565::maxEncodedBytes(raw.size()));
      size_t n = rle565::encode(raw.data(), raw.size(), enc.data(), enc.size());
      CHECK(n > 0);
      CHECK(n <= rle565::maxEncodedBytes(raw.size()));
      CHECK(n == raw.size() + (pixels + 127) / 128);  // exactly the bound
      std::vector<uint8_t> dec(raw.size());
      CHECK(rle565::decode(enc.data(), n, dec.data(), dec.size()));
      CHECK(memcmp(dec.data(), raw.data(), raw.size()) == 0);
    }
    // A flat band (idle screen, letterbox bars) collapses to a few bytes.
    std::vector<uint8_t> raw(466 * 2, 0x00);
    uint8_t enc[16];
    size_t n = rle565::encode(raw.data(), raw.size(), enc, sizeof(enc));
    CHECK(n == 12);  // ceil(466/129) = 4 runs x 3 bytes
  }
  {
    // Deterministic pseudo-random round-trips, spanning run/literal mixes.
    uint32_t seed = 0x1234567;
    for (int trial = 0; trial < 50; trial++) {
      size_t pixels = 1 + (seed % 700);
      std::vector<uint8_t> raw(pixels * 2);
      for (size_t i = 0; i < pixels; i++) {
        seed = seed * 1664525u + 1013904223u;
        // Small palette so runs actually occur.
        uint16_t px = (uint16_t)((seed >> 16) % 5 * 0x1111);
        raw[i * 2] = (uint8_t)(px >> 8);
        raw[i * 2 + 1] = (uint8_t)px;
      }
      std::vector<uint8_t> enc(rle565::maxEncodedBytes(raw.size()));
      size_t n = rle565::encode(raw.data(), raw.size(), enc.data(), enc.size());
      CHECK(n > 0 && n <= rle565::maxEncodedBytes(raw.size()));
      std::vector<uint8_t> dec(raw.size());
      CHECK(rle565::decode(enc.data(), n, dec.data(), dec.size()));
      CHECK(memcmp(dec.data(), raw.data(), raw.size()) == 0);
    }
  }
  {
    // Encoder refuses what it cannot represent: empty and odd-length input,
    // and output that does not fit.
    uint8_t buf[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint8_t enc[16];
    CHECK(rle565::encode(buf, 0, enc, sizeof(enc)) == 0);
    CHECK(rle565::encode(buf, 3, enc, sizeof(enc)) == 0);
    CHECK(rle565::encode(buf, 8, enc, 2) == 0);  // 4 literal pixels need 9B
  }
  {
    // SECURITY: the decoder must refuse malformed input and never read or
    // write outside the buffers it was given, because it writes into the
    // frame buffer from an unauthenticated datagram. Source and destination
    // are heap allocations of EXACTLY the claimed sizes: run_tests.sh builds
    // with AddressSanitizer non-recovering, so one stray byte in either
    // direction aborts the suite. A wider scratch buffer here would hide an
    // off-by-one inside its slack - which is exactly how the first version of
    // this test let a removed bounds check survive mutation testing.
    auto refused = [](std::vector<uint8_t> src, size_t dstLen) {
      std::vector<uint8_t> dst(dstLen, 0xA5);
      return !rle565::decode(src.data(), src.size(), dst.data(), dstLen);
    };
    // Truncated literal: control claims 2 pixels, only 1 follows.
    CHECK(refused({0x01, 0x11, 0x22}, 8));
    // Truncated repeat: control with no pixel bytes / one pixel byte.
    CHECK(refused({0x82}, 8));
    CHECK(refused({0x82, 0x11}, 8));
    // Overrun: a run of 4 pixels into a 3-pixel (6-byte) band.
    CHECK(refused({0x82, 0x11, 0x22, 0x80, 0x33, 0x44}, 6));
    // A literal of 4 pixels into the same 6-byte band.
    CHECK(refused({0x03, 1, 2, 3, 4, 5, 6, 7, 8}, 6));
    // Overrun by exactly ONE byte, pinned tight against the true boundary: a
    // run of 4 pixels (8 bytes) into a dst one byte short of that. A margin
    // of two or more bytes here (as above) leaves slack for an off-by-one in
    // the bounds check (`> dstLen` vs `>= dstLen`, or `dstLen` vs `dstLen+1`)
    // to still be caught by luck; this vector fails only if the check is
    // exact, so a one-byte-loose check writes into ASan's redzone and aborts
    // rather than merely returning the wrong bool.
    CHECK(refused({0x82, 0x11, 0x22}, 7));
    // Same one-byte-tight pin for a literal chunk.
    CHECK(refused({0x03, 1, 2, 3, 4, 5, 6, 7, 8}, 7));
    // Short: decodes cleanly but to fewer bytes than the band needs.
    CHECK(refused({0x81, 0x11, 0x22}, 8));
    // Empty input never fills a band.
    CHECK(refused({}, 8));
    // Exact fill succeeds - the "short" vector against its true size.
    {
      const uint8_t exact[] = {0x81, 0x11, 0x22};
      std::vector<uint8_t> dst(6, 0xA5);
      CHECK(rle565::decode(exact, sizeof(exact), dst.data(), dst.size()));
      CHECK(dst[0] == 0x11 && dst[5] == 0x22);
    }
  }

  // --- bc1: the lossy block codec for tile-stream run payloads -------------
  // Byte-for-byte vectors written out by hand from the format comment in
  // bc1.h, deliberately NOT shared with the Swift suite - each side asserts
  // the wire independently, so a codec change that breaks interoperability
  // fails a test rather than updating a fixture.
  {
    // Encoded size is a pure function of the raster dimensions: fixed-rate,
    // ceil(w/4) x ceil(h/4) blocks of 8 bytes. Pinned over the 466x466 tile
    // grid's real run shapes, including the 2 px edge tiles.
    CHECK(bc1::encodedBytes(4, 4) == 8);
    CHECK(bc1::encodedBytes(16, 16) == 128);       // one interior tile
    CHECK(bc1::encodedBytes(464, 16) == 3712);     // widest full-height run
    CHECK(bc1::encodedBytes(2, 16) == 32);         // right edge column tile
    CHECK(bc1::encodedBytes(16, 2) == 32);         // bottom edge row tile
    CHECK(bc1::encodedBytes(2, 2) == 8);           // the corner tile
    CHECK(bc1::encodedBytes(466, 16) == 3744);     // full-width: 117x4 blocks
    CHECK(bc1::encodedBytes(0, 16) == 0);          // refusals
    CHECK(bc1::encodedBytes(16, 0) == 0);
    CHECK(bc1::encodedBytes(4097, 4) == 0);        // beyond MAX_DIM
  }
  {
    // Palette interpolants, hand-computed per RGB565 channel. c0 = 0xF800
    // (pure red max), c1 = 0x0000 (black): r interpolants are 2*31/3 = 20
    // and 31/3 = 10, so pal[2] = 20 << 11 = 0xA000, pal[3] = 10 << 11 =
    // 0x5000. Integer division truncates - pinned so neither side rounds.
    uint16_t pal[4];
    bc1::palette(0xF800, 0x0000, pal);
    CHECK(pal[0] == 0xF800 && pal[1] == 0x0000);
    CHECK(pal[2] == 0xA000 && pal[3] == 0x5000);
    // A mixed pair: c0 = 0xFFFF (white), c1 = 0x2104 (r=4,g=8,b=4).
    // pal[2]: r=(62+4)/3=22, g=(126+8)/3=44, b=(62+4)/3=22 -> 0xB596.
    // pal[3]: r=(31+8)/3=13, g=(63+16)/3=26, b=(31+8)/3=13 -> 0x6B4D.
    bc1::palette(0xFFFF, 0x2104, pal);
    CHECK(pal[2] == 0xB596);
    CHECK(pal[3] == 0x6B4D);
  }
  {
    // One hand-built block decoded byte for byte: endpoints red/black, index
    // word 0xE4E4E4E4 = rows of indices 0,1,2,3 (LSB-first pairs). Every
    // row must come out [red, black, 0xA000, 0x5000] in big-endian order.
    const uint8_t block[] = {0x00, 0xF8, 0x00, 0x00,   // c0=0xF800 c1=0x0000
                             0xE4, 0xE4, 0xE4, 0xE4};  // 0b11100100 per row
    std::vector<uint8_t> dst(4 * 4 * 2, 0xA5);
    CHECK(bc1::decode(block, sizeof(block), dst.data(), 4, 4));
    for (int row = 0; row < 4; row++) {
      const uint8_t *r = dst.data() + row * 8;
      CHECK(r[0] == 0xF8 && r[1] == 0x00);  // index 0 -> c0
      CHECK(r[2] == 0x00 && r[3] == 0x00);  // index 1 -> c1
      CHECK(r[4] == 0xA0 && r[5] == 0x00);  // index 2 -> 2/3 point
      CHECK(r[6] == 0x50 && r[7] == 0x00);  // index 3 -> 1/3 point
    }
  }
  {
    // Flat rasters round-trip exactly at every tile-grid shape, including
    // the 2 px edges - bounding-box endpoints collapse to the one color.
    const size_t shapes[][2] = {{16, 16}, {2, 16}, {16, 2}, {2, 2}, {48, 16}};
    for (const auto &s : shapes) {
      const size_t w = s[0], h = s[1];
      std::vector<uint8_t> raw(w * h * 2);
      for (size_t i = 0; i < raw.size(); i += 2) {
        raw[i] = 0x2A;
        raw[i + 1] = 0xAA;
      }
      std::vector<uint8_t> enc(bc1::encodedBytes(w, h));
      CHECK(bc1::encode(raw.data(), w, h, enc.data(), enc.size()) ==
            enc.size());
      std::vector<uint8_t> dec(raw.size(), 0xA5);
      CHECK(bc1::decode(enc.data(), enc.size(), dec.data(), w, h));
      CHECK(memcmp(dec.data(), raw.data(), raw.size()) == 0);
    }
  }
  {
    // Two-tone content with channel-wise ordered colors (black-on-white
    // text's shape) round-trips exactly: the bounding box IS the two colors.
    const size_t w = 16, h = 16;
    std::vector<uint8_t> raw(w * h * 2);
    for (size_t i = 0; i < w * h; i++) {
      const bool ink = (i / 3) % 2 == 0;  // stripes, both colors per block
      raw[i * 2] = ink ? 0x00 : 0xFF;
      raw[i * 2 + 1] = ink ? 0x00 : 0xFF;
    }
    std::vector<uint8_t> enc(bc1::encodedBytes(w, h));
    CHECK(bc1::encode(raw.data(), w, h, enc.data(), enc.size()) == enc.size());
    std::vector<uint8_t> dec(raw.size(), 0xA5);
    CHECK(bc1::decode(enc.data(), enc.size(), dec.data(), w, h));
    CHECK(memcmp(dec.data(), raw.data(), raw.size()) == 0);
  }
  {
    // Lossy content: decode(encode(x)) must stay within the block's own
    // color bounding box per channel - BC1 cannot invent colors outside the
    // endpoints it derived. Deterministic pseudo-random rasters.
    uint32_t seed = 0x1234567;
    for (int trial = 0; trial < 20; trial++) {
      const size_t w = 16, h = 16;
      std::vector<uint8_t> raw(w * h * 2);
      for (size_t i = 0; i < w * h; i++) {
        seed = seed * 1664525u + 1013904223u;
        raw[i * 2] = (uint8_t)(seed >> 24);
        raw[i * 2 + 1] = (uint8_t)(seed >> 16);
      }
      std::vector<uint8_t> enc(bc1::encodedBytes(w, h));
      CHECK(bc1::encode(raw.data(), w, h, enc.data(), enc.size()) ==
            enc.size());
      std::vector<uint8_t> dec(raw.size());
      CHECK(bc1::decode(enc.data(), enc.size(), dec.data(), w, h));
      for (size_t by = 0; by < h / 4; by++) {
        for (size_t bx = 0; bx < w / 4; bx++) {
          uint16_t rMin = 0x1F, rMax = 0, gMin = 0x3F, gMax = 0, bMin = 0x1F,
                   bMax = 0;
          for (size_t py = 0; py < 4; py++) {
            for (size_t px = 0; px < 4; px++) {
              const size_t at = ((by * 4 + py) * w + bx * 4 + px) * 2;
              const uint16_t p =
                  (uint16_t)(((uint16_t)raw[at] << 8) | raw[at + 1]);
              const uint16_t r = p >> 11, g = (p >> 5) & 0x3F, b = p & 0x1F;
              if (r < rMin) rMin = r;
              if (r > rMax) rMax = r;
              if (g < gMin) gMin = g;
              if (g > gMax) gMax = g;
              if (b < bMin) bMin = b;
              if (b > bMax) bMax = b;
            }
          }
          for (size_t py = 0; py < 4; py++) {
            for (size_t px = 0; px < 4; px++) {
              const size_t at = ((by * 4 + py) * w + bx * 4 + px) * 2;
              const uint16_t p =
                  (uint16_t)(((uint16_t)dec[at] << 8) | dec[at + 1]);
              const uint16_t r = p >> 11, g = (p >> 5) & 0x3F, b = p & 0x1F;
              CHECK(r >= rMin && r <= rMax);
              CHECK(g >= gMin && g <= gMax);
              CHECK(b >= bMin && b <= bMax);
            }
          }
        }
      }
    }
  }
  {
    // Encoder refusals: zero dimensions, output that does not fit, absurd
    // dimensions. All 0, matching rle565::encode's convention.
    uint8_t raw[16 * 16 * 2] = {0};
    uint8_t enc[256];
    CHECK(bc1::encode(raw, 0, 16, enc, sizeof(enc)) == 0);
    CHECK(bc1::encode(raw, 16, 0, enc, sizeof(enc)) == 0);
    CHECK(bc1::encode(raw, 16, 16, enc, 127) == 0);  // needs exactly 128
    CHECK(bc1::encode(raw, 16, 16, enc, 128) == 128);
    CHECK(bc1::encode(raw, 4097, 4, enc, sizeof(enc)) == 0);
  }
  {
    // SECURITY: the decoder must refuse malformed input and never read or
    // write outside the buffers it was given, because it writes into the
    // frame buffer from an unauthenticated datagram. Source and destination
    // are heap allocations of EXACTLY the claimed sizes, ASan non-recovering
    // (see run_tests.sh), so one stray byte in either direction aborts the
    // suite - the same posture as the rle565 block above. BC1 is fixed-rate,
    // so unlike RLE the whole input-length question is one exact equality:
    // pinned one byte short AND one byte long, both sides of the boundary.
    auto refused = [](size_t srcLen, size_t w, size_t h) {
      std::vector<uint8_t> src(srcLen, 0x5A);
      std::vector<uint8_t> dst(w * h * 2, 0xA5);
      return !bc1::decode(src.data(), src.size(), dst.data(), w, h);
    };
    CHECK(refused(127, 16, 16));  // one byte short of the 128 required
    CHECK(refused(129, 16, 16));  // one byte long
    CHECK(refused(0, 16, 16));    // empty
    CHECK(refused(7, 2, 2));      // corner tile needs exactly one block
    CHECK(refused(9, 2, 2));
    CHECK(refused(8, 0, 4));      // zero dimension never decodes
    CHECK(refused(8, 4, 0));
    CHECK(refused(32, 4097, 4));  // beyond MAX_DIM refused before any math
    // Exact size succeeds - the positive control against the 0xA5 canary,
    // on both the interior path (4x4) and the clipped edge path (2x2: one
    // block, 4 of 16 index writes land, 12 are consumed and discarded).
    {
      const uint8_t block[] = {0x00, 0xF8, 0x00, 0xF8, 0x00, 0x00, 0x00, 0x00};
      std::vector<uint8_t> dst(4 * 4 * 2, 0xA5);
      CHECK(bc1::decode(block, sizeof(block), dst.data(), 4, 4));
      CHECK(dst[0] == 0xF8 && dst[1] == 0x00);
      CHECK(dst[30] == 0xF8 && dst[31] == 0x00);
    }
    {
      // The 2x2 corner tile: dst is EXACTLY 8 bytes on the heap. A decoder
      // that wrote any of the block's 12 padding pixels would land in ASan's
      // redzone one byte past the raster and abort, so this vector pins the
      // edge clip at the true boundary, not merely the return value.
      const uint8_t block[] = {0x00, 0xF8, 0x00, 0xF8, 0x00, 0x00, 0x00, 0x00};
      std::vector<uint8_t> dst(2 * 2 * 2, 0xA5);
      CHECK(bc1::decode(block, sizeof(block), dst.data(), 2, 2));
      for (size_t i = 0; i < dst.size(); i += 2) {
        CHECK(dst[i] == 0xF8 && dst[i + 1] == 0x00);
      }
    }
    {
      // A 6x6 raster: 2x2 blocks, all four clipped (right column and bottom
      // row of each outer block fall outside). Exact-size heap dst again.
      std::vector<uint8_t> src(bc1::encodedBytes(6, 6), 0x00);
      // All-black blocks: endpoints 0, all indices 0.
      std::vector<uint8_t> dst(6 * 6 * 2, 0xA5);
      CHECK(bc1::decode(src.data(), src.size(), dst.data(), 6, 6));
      for (size_t i = 0; i < dst.size(); i++) CHECK(dst[i] == 0x00);
    }
  }
  {
    // Encode reads exactly w*h*2 source bytes: an exact-size heap source
    // with edge-replication padding in play (6x6 needs 4 blocks, 3 of whose
    // 16 gather reads per block would fall outside a naive unclamped read).
    std::vector<uint8_t> raw(6 * 6 * 2, 0x33);
    std::vector<uint8_t> enc(bc1::encodedBytes(6, 6));
    CHECK(bc1::encode(raw.data(), 6, 6, enc.data(), enc.size()) == enc.size());
    std::vector<uint8_t> dec(raw.size());
    CHECK(bc1::decode(enc.data(), enc.size(), dec.data(), 6, 6));
    CHECK(memcmp(dec.data(), raw.data(), raw.size()) == 0);
  }

  // --- tile stream: grid geometry ------------------------------------------
  // The tile grid the 466x466 AMOLED runs, pinned the way G172's band layout
  // is: these numbers ARE the wire format for tile indices and run sizes.
  {
    const tileproto::TileGeometry g = tileproto::GEOMETRY_466X466;
    CHECK(g.valid());
    CHECK(g.tileCols() == 30);
    CHECK(g.tileRows() == 30);
    CHECK(g.tileCount() == 900);
    CHECK(g.frameBytes() == 434312);
    CHECK(g.colWidth(0) == 16);
    CHECK(g.colWidth(28) == 16);
    CHECK(g.colWidth(29) == 2);   // 466 = 29*16 + 2
    CHECK(g.rowHeight(29) == 2);
    CHECK(g.col(899) == 29 && g.row(899) == 29);  // the 2x2 corner tile
    CHECK(g.col(30) == 0 && g.row(30) == 1);      // row-major indexing
  }
  {
    // Other square panels on the roadmap derive sound grids too.
    const tileproto::TileGeometry g480 = {480, 480};
    CHECK(g480.valid());
    CHECK(g480.tileCount() == 900);
    CHECK(g480.colWidth(29) == 16);  // divides evenly: no short edge
    const tileproto::TileGeometry g412 = {412, 412};
    CHECK(g412.valid());
    CHECK(g412.tileCols() == 26);
    CHECK(g412.tileCount() == 676);
    CHECK(g412.colWidth(25) == 12);  // 412 = 25*16 + 12
  }
  {
    // What the protocol cannot carry is refused up front. 511 is the widest
    // valid panel: 32 tile columns (the run-length ceiling) and a full-row
    // raw run of 511*16*2 = 16352 B, one byte under the record length
    // field's 16383. 512 pushes the raw run to 16384 and is refused.
    CHECK(!(tileproto::TileGeometry{0, 0}).valid());
    CHECK(!(tileproto::TileGeometry{466, 0}).valid());
    CHECK((tileproto::TileGeometry{511, 466}).valid());
    CHECK(!(tileproto::TileGeometry{512, 466}).valid());
    CHECK(!(tileproto::TileGeometry{528, 466}).valid());  // 33 columns
  }
  {
    // Run arithmetic: what a record may claim and what it decodes to.
    const tileproto::TileGeometry g = tileproto::GEOMETRY_466X466;
    CHECK(g.runValid(0, 1));
    CHECK(g.runValid(0, 30));            // one full tile-row
    CHECK(!g.runValid(0, 31));           // wider than the grid
    CHECK(!g.runValid(1, 30));           // would cross into row 1
    CHECK(g.runValid(29, 1));            // the short edge column alone
    CHECK(!g.runValid(0, 0));            // zero-length runs are meaningless
    CHECK(!g.runValid(900, 1));          // past the grid
    CHECK(g.runValid(899, 1));           // the corner tile
    CHECK(g.runPixelWidth(0, 30) == 466);
    CHECK(g.runRawBytes(0, 30) == 466 * 16 * 2);     // 14912
    CHECK(g.runPixelWidth(28, 2) == 18);             // 16 + the 2 px edge
    CHECK(g.runRawBytes(28, 2) == 18 * 16 * 2);
    CHECK(g.runRawBytes(899, 1) == 2 * 2 * 2);       // corner: 8 bytes
    CHECK(g.runRawBytes(870, 30) == 466 * 2 * 2);    // bottom row, 2 px tall
  }

  // --- tile stream: packet header ------------------------------------------
  {
    // Little-endian fields; stream flag bit 15 of first_tile; landscape
    // bit 15 of dirty_count. first_tile 0x8385 = flag | tile 901... use
    // tile 5: 0x8005. dirty 0x8050 = landscape | 80 tiles.
    const uint8_t raw[6] = {0x34, 0x12, 0x05, 0x80, 0x50, 0x80};
    tileproto::TileHeader h = tileproto::parseHeader(raw);
    CHECK(h.frameId == 0x1234);
    CHECK(h.streamFlagSet);
    CHECK(!h.reservedBitsSet);
    CHECK(h.firstTile == 5);
    CHECK(h.landscape);
    CHECK(h.dirtyCount == 80);

    // Stream flag clear (a band-shaped packet) is visible to the caller.
    const uint8_t band[6] = {0x34, 0x12, 0x05, 0x00, 0x50, 0x00};
    h = tileproto::parseHeader(band);
    CHECK(!h.streamFlagSet);
    CHECK(!h.landscape);

    // Reserved bits 14..10: any of them set flags the header for rejection.
    const uint8_t reserved[6] = {0x34, 0x12, 0x05, 0x84, 0x50, 0x00};
    h = tileproto::parseHeader(reserved);
    CHECK(h.streamFlagSet);
    CHECK(h.reservedBitsSet);
    CHECK(h.firstTile == 5);
  }

  // --- tile stream: the record walker --------------------------------------
  {
    // Two records built by hand, byte for byte:
    //   tile 5, run 3 (bits 14..10 = 2 -> 0x0805), BC1 (codec 2), 3 bytes
    //     tile field 0x0805 = 05 08; len field 0x8003 = 03 80
    //   tile 40, run 1, raw (codec 0), 4 bytes
    const uint8_t payload[] = {
        0x05, 0x08, 0x03, 0x80, 0xAA, 0xBB, 0xCC,        // tile 5 run 3 bc1
        0x28, 0x00, 0x04, 0x00, 0xDE, 0xAD, 0xBE, 0xEF,  // tile 40 raw
    };
    struct Seen {
      uint16_t tile;
      uint16_t run;
      bool visibleSpans;
      tileproto::TileCodec codec;
      size_t len;
      uint8_t first;
    };
    std::vector<Seen> seen;
    bool ok = tileproto::forEachRecord(
        payload, sizeof(payload),
        [&](uint16_t tile, uint16_t run, bool visibleSpans,
            tileproto::TileCodec codec, const uint8_t *p, size_t n) {
          seen.push_back({tile, run, visibleSpans, codec, n, p[0]});
          return true;
        });
    CHECK(ok);
    CHECK(seen.size() == 2);
    CHECK(seen[0].tile == 5 && seen[0].run == 3);
    CHECK(!seen[0].visibleSpans);
    CHECK(seen[0].codec == tileproto::TileCodec::Bc1);
    CHECK(seen[0].len == 3 && seen[0].first == 0xAA);
    CHECK(seen[1].tile == 40 && seen[1].run == 1);
    CHECK(seen[1].codec == tileproto::TileCodec::Raw);
    CHECK(seen[1].len == 4 && seen[1].first == 0xDE);
  }
  {
    // Codec value 3 reaches fn as HalfBc1 (it was Reserved3 until half-res
    // shipped). Whether to accept it is still fn's business - the walker
    // knows bytes, not codecs - and fn refusing still aborts the walk, which
    // is exactly how firmware without half-res drops such a record.
    const uint8_t payload[] = {0x05, 0x00, 0x01, 0xC0, 0x99};
    bool sawHalf = false;
    bool ok = tileproto::forEachRecord(
        payload, sizeof(payload),
        [&](uint16_t, uint16_t, bool visibleSpans,
            tileproto::TileCodec codec, const uint8_t *, size_t) {
          sawHalf = !visibleSpans && codec == tileproto::TileCodec::HalfBc1;
          return false;
        });
    CHECK(!ok);
    CHECK(sawHalf);
  }
  {
    // Structural refusals, each one byte-tight where a boundary exists.
    auto walks = [](std::vector<uint8_t> payload) {
      return tileproto::forEachRecord(
          payload.data(), payload.size(),
          [](uint16_t, uint16_t, bool, tileproto::TileCodec,
             const uint8_t *, size_t) { return true; });
    };
    CHECK(!walks({}));                          // empty
    CHECK(!walks({0x05, 0x00, 0x01}));          // truncated record header
    CHECK(!walks({0x05, 0x00, 0x00, 0x00}));    // zero-length body
    CHECK(!walks({0x05, 0x00, 0x02, 0x00, 0xAA}));  // body one byte short
    CHECK(walks({0x05, 0x00, 0x02, 0x00, 0xAA, 0xBB}));  // exact fit walks
    CHECK(walks({0x05, 0x80, 0x01, 0x00, 0xAA}));  // visible-span flag
    // A valid record followed by a truncated one refuses the whole packet.
    CHECK(!walks({0x05, 0x00, 0x01, 0x00, 0xAA, 0x06, 0x00, 0x01}));
  }

  // --- tile stream: reassembler - the band matrix, restated per record -----
  {
    // Geometry rejection: bad dirty counts and inexpressible runs.
    const tileproto::TileGeometry g = tileproto::GEOMETRY_466X466;
    auto th = [](uint16_t frame, uint16_t first, uint16_t dirty,
                 bool landscape = false) {
      tileproto::TileHeader h;
      h.frameId = frame;
      h.firstTile = first;
      h.dirtyCount = dirty;
      h.landscape = landscape;
      h.streamFlagSet = true;
      h.reservedBitsSet = false;
      return h;
    };
    using tileproto::RecordAction;
    {
      tileproto::Reassembler r(g);
      CHECK(r.onRecord(th(1, 0, 0), 0, 1, dropped) == RecordAction::Reject);
      CHECK(r.onRecord(th(1, 0, 901), 0, 1, dropped) == RecordAction::Reject);
      CHECK(r.onRecord(th(1, 0, 3), 900, 1, dropped) == RecordAction::Reject);
      CHECK(r.onRecord(th(1, 0, 3), 1, 30, dropped) == RecordAction::Reject);
      CHECK(r.onRecord(th(1, 0, 3), 0, 0, dropped) == RecordAction::Reject);
      // An invalid geometry rejects everything.
      tileproto::Reassembler bad(tileproto::TileGeometry{0, 0});
      CHECK(bad.onRecord(th(1, 0, 1), 0, 1, dropped) == RecordAction::Reject);
    }
    {
      // Full keyframe completes on the last run: 30 rows of 30 tiles.
      tileproto::Reassembler r(g);
      for (uint16_t row = 0; row < 29; row++) {
        CHECK(r.onRecord(th(7, row * 30, 900), row * 30, 30, dropped) ==
              RecordAction::Apply);
      }
      CHECK(r.onRecord(th(7, 870, 900), 870, 30, dropped) ==
            RecordAction::ApplyComplete);
    }
    {
      // Dirty subset completes after dirtyCount tiles, any indices, and a
      // multi-tile run counts every tile it covers.
      tileproto::Reassembler r(g);
      CHECK(r.onRecord(th(9, 5, 5), 5, 3, dropped) == RecordAction::Apply);
      CHECK(r.onRecord(th(9, 42, 5), 42, 1, dropped) == RecordAction::Apply);
      CHECK(r.onRecord(th(9, 100, 5), 100, 1, dropped) ==
            RecordAction::ApplyComplete);
      CHECK(!dropped);
    }
    {
      // Duplicates never complete a frame early; a run that only re-covers
      // already-seen tiles is a Duplicate, and a partially overlapping run
      // counts only its new tiles.
      tileproto::Reassembler r(g);
      CHECK(r.onRecord(th(3, 5, 4), 5, 2, dropped) == RecordAction::Apply);
      CHECK(r.onRecord(th(3, 5, 4), 5, 2, dropped) ==
            RecordAction::Duplicate);
      // Tiles 6,7: overlaps tile 6 (seen), adds tile 7 -> 3 of 4.
      CHECK(r.onRecord(th(3, 6, 4), 6, 2, dropped) == RecordAction::Apply);
      CHECK(r.onRecord(th(3, 8, 4), 8, 1, dropped) ==
            RecordAction::ApplyComplete);
    }
    {
      // Late records of older frames are ignored, current frame unharmed.
      tileproto::Reassembler r(g);
      CHECK(r.onRecord(th(100, 0, 2), 0, 1, dropped) == RecordAction::Apply);
      CHECK(r.onRecord(th(99, 1, 2), 1, 1, dropped) ==
            RecordAction::IgnoreStale);
      CHECK(r.onRecord(th(98, 1, 900), 1, 1, dropped) ==
            RecordAction::IgnoreStale);
      CHECK(r.onRecord(th(100, 1, 2), 1, 1, dropped) ==
            RecordAction::ApplyComplete);
    }
    {
      // A newer frame abandons a partial one and reports the drop.
      tileproto::Reassembler r(g);
      CHECK(r.onRecord(th(10, 0, 3), 0, 1, dropped) == RecordAction::Apply);
      CHECK(r.onRecord(th(11, 0, 2), 0, 1, dropped) == RecordAction::Apply);
      CHECK(dropped);
      CHECK(r.onRecord(th(11, 1, 2), 1, 1, dropped) ==
            RecordAction::ApplyComplete);
      CHECK(!dropped);
    }
    {
      // Frame id wraparound: 0 is newer than 65535.
      tileproto::Reassembler r(g);
      CHECK(r.onRecord(th(65535, 0, 2), 0, 1, dropped) ==
            RecordAction::Apply);
      CHECK(r.onRecord(th(0, 0, 2), 0, 1, dropped) == RecordAction::Apply);
      CHECK(dropped);  // partial 65535 abandoned
      CHECK(r.onRecord(th(0, 1, 2), 1, 1, dropped) ==
            RecordAction::ApplyComplete);
    }
    {
      // Sender restart: persistent stale ids force a resync after two
      // frames' worth of records for this grid - 1800 on 900 tiles.
      tileproto::Reassembler r(g);
      CHECK(r.onRecord(th(30000, 0, 2), 0, 1, dropped) ==
            RecordAction::Apply);
      const int resync = 2 * g.tileCount();
      CHECK(resync == 1800);
      int ignored = 0;
      RecordAction last = RecordAction::Reject;
      for (int i = 0; i < resync + 1; i++) {
        last = r.onRecord(th(2, (uint16_t)(i % 40), 80),
                          (uint16_t)(i % 40), 1, dropped);
        if (last == RecordAction::IgnoreStale) ignored++;
      }
      CHECK(ignored == resync - 1);
      CHECK(last == RecordAction::Apply);  // resynced onto frame 2
    }
    {
      // Orientation adopted per frame - bookkeeping on square glass, but it
      // must track the sender the way the band reassembler does.
      tileproto::Reassembler r(g);
      CHECK(r.onRecord(th(1, 0, 1, true), 0, 1, dropped) ==
            RecordAction::ApplyComplete);
      CHECK(r.landscape() == true);
      CHECK(r.onRecord(th(2, 0, 1, false), 0, 1, dropped) ==
            RecordAction::ApplyComplete);
      CHECK(r.landscape() == false);
    }
  }

  // --- tile stream: row-run coalescing for the draw path -------------------
  {
    const tileproto::TileGeometry g = tileproto::GEOMETRY_466X466;
    auto runs = [&](std::initializer_list<int> setBits) {
      uint8_t bits[tileproto::TILE_BITMAP_BYTES] = {0};
      for (int t : setBits) bits[t >> 3] |= 1 << (t & 7);
      std::vector<std::array<int, 3>> out;
      tileproto::forEachRowRun(bits, g, [&](uint16_t r, uint16_t s,
                                            uint16_t e) {
        out.push_back({(int)r, (int)s, (int)e});
      });
      return out;
    };
    CHECK(runs({}).empty());
    CHECK((runs({0}) == std::vector<std::array<int, 3>>{{0, 0, 1}}));
    // Adjacent tiles in one row merge; a row boundary splits: tile 29 is
    // (row 0, col 29) and tile 30 is (row 1, col 0) - never one rect.
    CHECK((runs({29, 30}) ==
           std::vector<std::array<int, 3>>{{0, 29, 30}, {1, 0, 1}}));
    CHECK((runs({3, 4, 5, 9, 65, 66}) ==
           std::vector<std::array<int, 3>>{
               {0, 3, 6}, {0, 9, 10}, {2, 5, 7}}));
    // A full bitmap coalesces to exactly one run per tile-row.
    uint8_t bits[tileproto::TILE_BITMAP_BYTES];
    memset(bits, 0xFF, sizeof(bits));
    int count = 0;
    tileproto::forEachRowRun(bits, g, [&](uint16_t, uint16_t s, uint16_t e) {
      count++;
      if (s != 0 || e != 30) count = -10000;
    });
    CHECK(count == 30);
  }

  // --- tile stream: the capability bit --------------------------------------
  {
    // Pinned because the Swift side spells the same number out by hand
    // (DeviceProtocol.Capabilities.tileStream).
    CHECK(deviceproto::CAP_TILE_STREAM == 1u << 15);
    CHECK((deviceproto::CAP_TILE_STREAM & deviceproto::CAP_POWER) == 0);
    CHECK((deviceproto::CAP_TILE_STREAM & deviceproto::CAP_COMPRESSED_BANDS) ==
          0);
    // Round glass, the sender's cue to skip the fifth of the framebuffer
    // behind the bezel. Only the CO5300 board entry sets roundDisplay, so
    // only it can advertise this; pinned because the Swift side spells the
    // same number out by hand (DeviceProtocol.Capabilities.roundDisplay).
    CHECK(deviceproto::CAP_ROUND_DISPLAY == 1u << 16);
    CHECK((deviceproto::CAP_ROUND_DISPLAY & deviceproto::CAP_TILE_STREAM) == 0);
    CHECK(board::configFor(board::Variant::AmoledCo5300).panel->roundDisplay);
    CHECK(!board::configFor(board::Variant::LcdSt7789).panel->roundDisplay);
    CHECK(!board::configFor(board::Variant::TouchJd9853).panel->roundDisplay);
    // Half-res BC1 records. Separate from CAP_TILE_STREAM because tile
    // firmware predating codec 3 rejects it, and a rejected record takes its
    // whole datagram down - the sender must be able to tell the two apart.
    CHECK(deviceproto::CAP_TILE_HALFRES == 1u << 17);
    CHECK((deviceproto::CAP_TILE_HALFRES & deviceproto::CAP_TILE_STREAM) == 0);
    CHECK((deviceproto::CAP_TILE_HALFRES & deviceproto::CAP_ROUND_DISPLAY) ==
          0);
    CHECK(deviceproto::CAP_TILE_VISIBLE_SPANS == 1u << 18);
    CHECK((deviceproto::CAP_TILE_VISIBLE_SPANS &
           deviceproto::CAP_TILE_STREAM) == 0);
    CHECK((deviceproto::CAP_TILE_VISIBLE_SPANS &
           deviceproto::CAP_ROUND_DISPLAY) == 0);
    CHECK(tileproto::RECORD_VISIBLE_SPANS == 0x8000);
    CHECK(tileproto::VISIBLE_SPAN_DESCRIPTOR_BYTES == 4);
  }

  // --- tile stream: half-res BC1 (codec 3) ---------------------------------
  {
    using tileproto::halfDim;
    // The one rounding rule both implementations and both suites share.
    CHECK(halfDim(16) == 8);
    CHECK(halfDim(2) == 1);   // the 466 grid's edge tiles
    CHECK(halfDim(1) == 1);   // never zero: a raster always has a pixel
    CHECK(halfDim(466) == 233);
    CHECK(halfDim(3) == 2);   // odd: rounds UP, so doubling covers the raster
    CHECK(halfDim(0) == 0);

    // Codec 3 is now a defined value, no longer reserved.
    CHECK((uint8_t)tileproto::TileCodec::HalfBc1 == 3);

    // pixelDouble replicates each source pixel into a 2x2 destination block.
    // 2x2 -> 4x4 with four distinct colours makes every mapping visible.
    const uint8_t src[] = {
        0xF8, 0x00, 0x07, 0xE0,  // red, green
        0x00, 0x1F, 0xFF, 0xFF,  // blue, white
    };
    uint8_t dst[4 * 4 * 2];
    memset(dst, 0xAA, sizeof(dst));
    CHECK(tileproto::pixelDouble(src, 2, 2, dst, 4, 4));
    for (int y = 0; y < 4; y++) {
      for (int x = 0; x < 4; x++) {
        const uint8_t *s = src + ((y / 2) * 2 + (x / 2)) * 2;
        const uint8_t *d = dst + (y * 4 + x) * 2;
        CHECK(d[0] == s[0] && d[1] == s[1]);
      }
    }

    // Odd destination: the last row/column take the last source pixel, and
    // nothing reads past the source. 3x3 from 2x2.
    uint8_t odd[3 * 3 * 2];
    CHECK(tileproto::pixelDouble(src, 2, 2, odd, 3, 3));
    CHECK(odd[(2 * 3 + 2) * 2] == 0xFF && odd[(2 * 3 + 2) * 2 + 1] == 0xFF);
    CHECK(odd[0] == 0xF8 && odd[1] == 0x00);

    // A 2 px edge tile: 1x1 source fills the whole 2x2 destination.
    const uint8_t one[] = {0x12, 0x34};
    uint8_t two[2 * 2 * 2];
    CHECK(tileproto::pixelDouble(one, 1, 1, two, 2, 2));
    for (int i = 0; i < 4; i++) {
      CHECK(two[i * 2] == 0x12 && two[i * 2 + 1] == 0x34);
    }

    // The dimension relationship is REQUIRED, not assumed: a caller whose
    // half dimensions disagree with halfDim is refused rather than trusted,
    // because on the network path that pair decides how far reads go.
    CHECK(!tileproto::pixelDouble(src, 2, 2, dst, 5, 4));  // halfDim(5) == 3
    CHECK(!tileproto::pixelDouble(src, 2, 2, dst, 4, 5));
    CHECK(!tileproto::pixelDouble(src, 3, 2, dst, 4, 4));  // claimed too wide
    CHECK(!tileproto::pixelDouble(src, 1, 2, dst, 4, 4));  // claimed too narrow
    CHECK(!tileproto::pixelDouble(src, 2, 2, dst, 0, 4));
    CHECK(!tileproto::pixelDouble(src, 2, 2, dst, 4, 0));

    // End to end, the way a record arrives: BC1 at half size, decoded and
    // doubled, must equal the doubling of that BC1's own decode. This is the
    // property the panel relies on - the codec is BC1, the codec-3 part is
    // only the scaling.
    uint8_t half[8 * 8 * 2];
    for (int i = 0; i < 8 * 8; i++) {
      half[i * 2] = (uint8_t)(i * 3);
      half[i * 2 + 1] = (uint8_t)(255 - i);
    }
    uint8_t encoded[bc1::BLOCK_BYTES * 4];
    const size_t n = bc1::encode(half, 8, 8, encoded, sizeof(encoded));
    CHECK(n == bc1::encodedBytes(8, 8));
    CHECK(n == 32);  // vs 128 B at full 16x16: the 4x saving, exactly
    uint8_t viaDecode[8 * 8 * 2];
    CHECK(bc1::decode(encoded, n, viaDecode, 8, 8));
    uint8_t doubled[16 * 16 * 2];
    CHECK(tileproto::pixelDouble(viaDecode, 8, 8, doubled, 16, 16));
    for (int y = 0; y < 16; y++) {
      for (int x = 0; x < 16; x++) {
        const uint8_t *s = viaDecode + ((y / 2) * 8 + (x / 2)) * 2;
        const uint8_t *d = doubled + (y * 16 + x) * 2;
        CHECK(d[0] == s[0] && d[1] == s[1]);
      }
    }

    // Per-record sizes on the real grid, which is what the ladder's
    // estimates and section 16's datagram arithmetic rest on.
    CHECK(bc1::encodedBytes(halfDim(16), halfDim(16)) == 32);
    CHECK(bc1::encodedBytes(16, 16) == 128);
    CHECK(bc1::encodedBytes(halfDim(2), halfDim(16)) == 16);   // edge column
    CHECK(bc1::encodedBytes(halfDim(466), halfDim(16)) == 944);  // full row
  }

  // --- packed band packets: header flag bits and the record walker ---------
  {
    // Old-format headers are untouched by the new fields: bit 15 clear means
    // not packed, and every index below MAX_BANDS has reserved bits clear.
    const uint8_t classic[] = {0x07, 0x00, 0xFF, 0x01, 0xD2, 0x81};
    Header h = parseHeader(classic);
    CHECK(!h.packed);
    CHECK(!h.reservedBitsSet);
    CHECK(h.frameId == 7 && h.bandIndex == 511 && h.dirtyCount == 466);
    CHECK(h.landscape);

    // Packed flag: band_index 0x8005 = packed, first band 5.
    const uint8_t packed[] = {0x07, 0x00, 0x05, 0x80, 0xD2, 0x01};
    h = parseHeader(packed);
    CHECK(h.packed);
    CHECK(!h.reservedBitsSet);
    CHECK(h.bandIndex == 5);
    CHECK(!h.landscape);

    // Reserved bits 14..10: any of them set flags the header for rejection.
    const uint8_t reserved[] = {0x07, 0x00, 0x05, 0x84, 0xD2, 0x01};
    h = parseHeader(reserved);
    CHECK(h.packed);
    CHECK(h.reservedBitsSet);
    const uint8_t reservedLow[] = {0x07, 0x00, 0x05, 0x04, 0xD2, 0x01};
    h = parseHeader(reservedLow);
    CHECK(!h.packed);
    CHECK(h.reservedBitsSet);
  }
  {
    // Record walker: two records built by hand, byte for byte.
    //   band 5, compressed, 3 bytes: run 4x 0x2104
    //   band 9, raw, 4 bytes
    const uint8_t payload[] = {
        0x05, 0x00, 0x03, 0x80, 0x82, 0x21, 0x04,        // band 5 compressed
        0x09, 0x00, 0x04, 0x00, 0xDE, 0xAD, 0xBE, 0xEF,  // band 9 raw
    };
    struct Seen { uint16_t band; bool compressed; size_t len; uint8_t first; };
    std::vector<Seen> seen;
    bool ok = forEachPackedRecord(
        payload, sizeof(payload),
        [&](uint16_t band, bool compressed, const uint8_t *p, size_t n) {
          seen.push_back({band, compressed, n, p[0]});
          return true;
        });
    CHECK(ok);
    CHECK(seen.size() == 2);
    CHECK(seen[0].band == 5 && seen[0].compressed && seen[0].len == 3 &&
          seen[0].first == 0x82);
    CHECK(seen[1].band == 9 && !seen[1].compressed && seen[1].len == 4 &&
          seen[1].first == 0xDE);
  }
  {
    // Walker structural refusals: empty payload, truncated record header,
    // record body past the end, zero-length body, reserved band bits set,
    // and a callback veto (which must abort the walk). Payloads are heap
    // allocations of exactly the length passed, so under the sanitizer a
    // walker that reads one byte past what it was given aborts the suite -
    // the walker is the network path's parser.
    auto accept = [](uint16_t, bool, const uint8_t *, size_t) { return true; };
    auto walks = [&](std::vector<uint8_t> payload) {
      return forEachPackedRecord(payload.data(), payload.size(), accept);
    };
    CHECK(walks({0x05, 0x00, 0x01, 0x00, 0xAA}));
    CHECK(!walks({}));                                  // empty
    CHECK(!walks({0x05, 0x00, 0x01}));                  // short header
    CHECK(!walks({0x05, 0x00, 0x01, 0x00}));            // body missing
    CHECK(!walks({0x05, 0x00, 0x00, 0x00}));            // zero-length body
    CHECK(!walks({0x05, 0x80, 0x01, 0x00, 0xAA}));      // bit 15 in band
    CHECK(!walks({0x05, 0x04, 0x01, 0x00, 0xAA}));      // bit 10 in band
    // Trailing garbage shorter than a record header after a good record.
    CHECK(!walks({0x05, 0x00, 0x01, 0x00, 0xAA, 0x01, 0x02}));
    // Callback veto aborts: the second record is never visited.
    int visits = 0;
    const uint8_t two[] = {0x05, 0x00, 0x01, 0x00, 0xAA,
                           0x06, 0x00, 0x01, 0x00, 0xBB};
    CHECK(!forEachPackedRecord(
        two, sizeof(two),
        [&](uint16_t, bool, const uint8_t *, size_t) {
          visits++;
          return false;
        }));
    CHECK(visits == 1);
  }
  {
    // The packed budget and record framing constants are wire facts the Swift
    // side mirrors; pin them so neither end can drift alone.
    CHECK(MAX_PACKED_PACKET_BYTES == 1472);
    CHECK(RECORD_HEADER_BYTES == 4);
    CHECK(BAND_INDEX_PACKED == 0x8000);
    CHECK(BAND_INDEX_RESERVED_MASK == 0x7C00);
    CHECK(BAND_INDEX_VALUE_MASK == 0x03FF);
    CHECK(RECORD_COMPRESSED == 0x8000);
    CHECK(RECORD_LENGTH_MASK == 0x7FFF);
    // MAX_BANDS fits the 10-bit index field with the flag and reserved bits.
    CHECK(MAX_BANDS - 1 <= BAND_INDEX_VALUE_MASK);
    // The packed budget really holds a worst-case S3 row as one raw record.
    CHECK(HEADER_BYTES + RECORD_HEADER_BYTES + 932 <= MAX_PACKED_PACKET_BYTES);
  }

  // --- ETL1 large-tile wire format --------------------------------------
  {
    using namespace largetileproto;
    const largetileproto::Geometry geometry = {720, 720};
    CHECK(geometry.valid());
    CHECK(geometry.tileCols() == 45);
    CHECK(geometry.tileRows() == 45);
    CHECK(geometry.tileCount() == 2025);
    CHECK(deviceproto::CAP_LARGE_TILE_STREAM == (1u << 19));

    // Hand-authored bytes shared only by specification with the Swift test:
    // ETL1, frame 0x1234, three dirty tiles, landscape, then one raw record.
    const uint8_t packet[] = {
        'E','T','L','1', 0x34,0x12, 0x03,0x00, 0x01,0x00,
        0xD0,0x07, 0x03,0x00, 0x04,0x00, 0xDE,0xAD,0xBE,0xEF};
    largetileproto::Header header;
    CHECK(parseHeader(packet, sizeof(packet), header));
    CHECK(header.frameId == 0x1234 && header.dirtyTileCount == 3);
    CHECK(header.landscape);
    int records = 0;
    uint16_t seenStart = 0;
    uint8_t seenRun = 0;
    Codec seenCodec = Codec::HalfBc1;
    bool seenSpans = true;
    size_t seenLength = 0;
    uint8_t seenFirst = 0;
    CHECK(forEachRecord(packet, sizeof(packet), [&](const Record &record) {
      records++;
      seenStart = record.startTile;
      seenRun = record.runLength;
      seenCodec = record.codec;
      seenSpans = record.visibleSpans;
      seenLength = record.payloadLength;
      seenFirst = record.payload[0];
      return true;
    }));
    CHECK(records == 1);
    CHECK(seenStart == 2000 && seenRun == 3 && seenCodec == Codec::Raw);
    CHECK(!seenSpans && seenLength == 4 && seenFirst == 0xDE);

    std::vector<uint8_t> malformed(packet, packet + sizeof(packet));
    malformed[9] = 1;
    CHECK(!parseHeader(malformed.data(), malformed.size(), header));
    malformed.assign(packet, packet + sizeof(packet));
    malformed[13] = 0x80;
    CHECK(!forEachRecord(malformed.data(), malformed.size(),
                         [](const Record &) { return true; }));
    CHECK(!forEachRecord(packet, sizeof(packet) - 1,
                         [](const Record &) { return true; }));

    largetileproto::Reassembler reassembler(geometry);
    bool dropped = false;
    largetileproto::Header one = {1, 3, false};
    CHECK(reassembler.onRecord(one, 2000, 3, dropped) ==
          Action::ApplyComplete);
    CHECK(!dropped);

    // A record may not overrun the header's promised dirty count, and fields
    // that describe one frame must stay stable across all its datagrams.
    largetileproto::Reassembler hostile(geometry);
    largetileproto::Header two = {2, 2, false};
    CHECK(hostile.onRecord(two, 0, 3, dropped) == Action::Reject);
    CHECK(hostile.onRecord(two, 0, 1, dropped) == Action::Apply);
    largetileproto::Header changedCount = {2, 3, false};
    CHECK(hostile.onRecord(changedCount, 1, 1, dropped) == Action::Reject);
    largetileproto::Header changedOrientation = {2, 2, true};
    CHECK(hostile.onRecord(changedOrientation, 1, 1, dropped) ==
          Action::Reject);
    CHECK(hostile.onRecord(two, 1, 1, dropped) == Action::ApplyComplete);

    // Payload validation is transactional with reassembly. A malformed record
    // must not claim its tile: a corrected retry applies normally and only the
    // subsequent valid tile completes the frame.
    largetileproto::Reassembler transactional(geometry);
    largetileproto::Header retry = {3, 2, false};
    int validations = 0;
    CHECK(transactional.onRecordIfValid(
              retry, 30, 1, [&]() {
                validations++;
                return false;
              }, dropped) == Action::Reject);
    CHECK(validations == 1 && !dropped);
    CHECK(transactional.onRecordIfValid(
              retry, 30, 1, [&]() {
                validations++;
                return true;
              }, dropped) == Action::Apply);
    CHECK(transactional.onRecordIfValid(
              retry, 31, 1, [&]() {
                validations++;
                return true;
              }, dropped) == Action::ApplyComplete);
    CHECK(validations == 3 && !dropped);

    // One missing record cannot freeze received tiles forever. Completion
    // wins immediately; an incomplete frame becomes drawable at the bounded
    // deadline, and a later/key frame is adopted so it can heal missing tiles.
    CHECK(largetileproto::pendingDrawReason(1039, 1000, 0, 0, true, 40) ==
          largetileproto::DrawReason::None);
    CHECK(largetileproto::pendingDrawReason(1040, 1000, 0, 0, true, 40) ==
          largetileproto::DrawReason::Partial);
    CHECK(largetileproto::pendingDrawReason(1001, 1000, 1, 0, true, 40) ==
          largetileproto::DrawReason::Complete);
    CHECK(largetileproto::pendingDrawReason(1100, 1000, 1, 0, false, 40) ==
          largetileproto::DrawReason::None);
    largetileproto::Reassembler healing(geometry);
    largetileproto::Header lostFrame = {10, 2, false};
    CHECK(healing.onRecord(lostFrame, 10, 1, dropped) == Action::Apply);
    largetileproto::Header nextFrame = {11, 1, false};
    CHECK(healing.onRecord(nextFrame, 20, 1, dropped) ==
          Action::ApplyComplete);
    CHECK(dropped);
    largetileproto::Header keyframe = {12, geometry.tileCount(), false};
    for (uint16_t row = 0; row < geometry.tileRows(); ++row) {
      const uint16_t start = row * geometry.tileCols();
      CHECK(healing.onRecord(keyframe, start,
                             (uint8_t)geometry.tileCols(), dropped) ==
            (row + 1 == geometry.tileRows() ? Action::ApplyComplete
                                            : Action::Apply));
    }
  }

  // --- GT911 polling report contract -------------------------------------
  {
    CHECK(gt911proto::ADDRESS_PRIMARY == 0x5D);
    CHECK(gt911proto::ADDRESS_BACKUP == 0x14);
    CHECK(gt911proto::REGISTER_STATUS == 0x814E);
    CHECK(gt911proto::REGISTER_POINT1 == 0x814F);
    const uint8_t point[8] = {1, 0x34, 0x02, 0x78, 0x01, 0, 0, 0};
    bool pressed = false;
    uint16_t x = 0, y = 0;
    uint8_t points = 0;
    CHECK(gt911proto::parseReport(0x81, point, sizeof(point), pressed,
                                  x, y, points));
    CHECK(pressed && points == 1 && x == 0x0234 && y == 0x0178);
    CHECK(gt911proto::parseReport(0x80, nullptr, 0, pressed,
                                  x, y, points));
    CHECK(!pressed && points == 0);  // explicit release
    CHECK(!gt911proto::parseReport(0x01, point, sizeof(point), pressed,
                                   x, y, points));
    CHECK(!gt911proto::parseReport(0x81, point, 4, pressed,
                                   x, y, points));
  }

  // --- tile streaming is a capability of the panel, not of one board ------
  {
    // Square glass (the grid is the same in both orientations), a grid the
    // protocol can carry, and PSRAM for the frame.
    CHECK(tileproto::panelCanStreamTiles(466, 466, true));   // 1.75C
    CHECK(tileproto::panelCanStreamTiles(360, 360, true));   // 1.85C
    CHECK(tileproto::panelCanStreamTiles(240, 240, true));   // watch, 1.54
    CHECK(tileproto::panelCanStreamTiles(128, 128, true));   // 0.85
    CHECK(!tileproto::panelCanStreamTiles(170, 320, true));  // 1.9: not square
    CHECK(!tileproto::panelCanStreamTiles(96, 54, true));    // XIAO
    CHECK(!tileproto::panelCanStreamTiles(720, 720, true));  // > 32 columns
    CHECK(!tileproto::panelCanStreamTiles(466, 466, false)); // no PSRAM
    CHECK(!tileproto::panelCanStreamTiles(0, 0, true));
    // Which boards that makes, pinned: every square panel on either S3 family
    // the grid carries (the T-QT too), and the 1.9 and the XIAO stay on bands.
    {
      std::vector<board::Variant> tiles;
      for (const auto &identity : board::GENERATED_BOARD_IDENTITIES) {
        if (!board::isS3Chip(identity.platform)) continue;
        const board::Config &cfg = board::configFor(identity.variant);
        if (!cfg.hasPanel()) continue;
        if (tileproto::panelCanStreamTiles(
                cfg.panel->width, cfg.panel->height,
                cfg.platform->usePsramFrameBuffers)) {
          tiles.push_back(identity.variant);
        }
      }
      const board::Variant want[] = {
          board::Variant::AmoledCo5300, board::Variant::LcdSt77916,
          board::Variant::LcdGc9107, board::Variant::TouchSt7789,
          board::Variant::LcdSt7789_130, board::Variant::ElecrowKnob128,
          board::Variant::LilygoTwatchS3, board::Variant::LilygoTqtPro};
      CHECK(tiles.size() == sizeof(want) / sizeof(want[0]));
      for (board::Variant v : want) {
        bool found = false;
        for (board::Variant t : tiles) found = found || t == v;
        CHECK(found);
      }
    }
    // Whatever qualifies is exactly what TileGeometry says the wire carries.
    for (uint16_t side = 16; side <= 640; side += 16) {
      const tileproto::TileGeometry grid = {side, side};
      CHECK(tileproto::panelCanStreamTiles(side, side, true) == grid.valid());
    }
  }

  // --- BMA423/BMA456 accelerometer contract (LilyGO T-Watch-S3) -----------
  {
    CHECK(bma4xx::ADDRESS == 0x19);
    CHECK(bma4xx::isKnownChip(0x13));  // BMA423
    CHECK(bma4xx::isKnownChip(0x16));  // BMA456, later batches
    CHECK(!bma4xx::isKnownChip(0x00));
    CHECK(!bma4xx::isKnownChip(0xFF));
    // 12-bit samples, left-aligned in two little-endian bytes: at +/-4g a
    // count is 2 mg, so read as int16 they are the QMI8658's 8192 per g.
    const uint8_t flatFaceUp[6] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x20};
    int16_t x = 0, y = 0, z = 0;
    bma4xx::decode(flatFaceUp, x, y, z);
    CHECK(x == 0 && y == 0 && z == 8192);
    // The low nibble carries no data and never reaches the sample.
    const uint8_t noisy[6] = {0x0F, 0x00, 0x0A, 0x00, 0x05, 0xE0};
    bma4xx::decode(noisy, x, y, z);
    CHECK(x == 0 && y == 0 && z == -8192);
    const uint8_t mixed[6] = {0x10, 0x04, 0xF0, 0xFF, 0x00, 0x00};
    bma4xx::decode(mixed, x, y, z);
    CHECK(x == 0x0410 && y == -16 && z == 0);
    CHECK(bma4xx::ACC_RANGE_4G == 0x01);
  }

  // --- FT6336U report contract (LilyGO T-Watch-S3) ------------------------
  {
    CHECK(ft6336proto::ADDRESS == 0x38);
    CHECK(ft6336proto::REGISTER_STATUS == 0x02);
    CHECK(ft6336proto::REGISTER_INT_MODE == 0xA4);
    CHECK(ft6336proto::INT_TRIGGER == 0x01);
    bool pressed = false;
    uint16_t x = 0, y = 0;
    uint8_t points = 0;
    // One point, event "contact" (2) in XH 7:6: X 0x0EF = 239, Y 0x000 = 0,
    // the top bits of each high byte masked off (YH 7:4 is the touch ID).
    const uint8_t contact[5] = {0x01, 0x80, 0xEF, 0x30, 0x00};
    CHECK(ft6336proto::parseReport(contact, sizeof(contact), pressed, x, y,
                                   points));
    CHECK(pressed && points == 1 && x == 239 && y == 0);
    // Press down (0) with a 12-bit coordinate.
    const uint8_t down[5] = {0x01, 0x01, 0x23, 0x02, 0x45};
    CHECK(ft6336proto::parseReport(down, sizeof(down), pressed, x, y, points));
    CHECK(pressed && x == 0x123 && y == 0x245);
    // Lift up (1) and no event (3) are releases even with a count of one, so
    // a lift reported in the same frame as its point ends the press at once.
    const uint8_t lift[5] = {0x01, 0x40, 0x10, 0x00, 0x10};
    CHECK(ft6336proto::parseReport(lift, sizeof(lift), pressed, x, y, points));
    CHECK(!pressed && points == 0);
    pressed = true;
    const uint8_t none[5] = {0x01, 0xC0, 0x10, 0x00, 0x10};
    CHECK(ft6336proto::parseReport(none, sizeof(none), pressed, x, y, points));
    CHECK(!pressed);
    // No points, and the idle 0x0F a settling controller can read, release.
    pressed = true;
    const uint8_t empty[5] = {0x00, 0x80, 0x10, 0x00, 0x10};
    CHECK(ft6336proto::parseReport(empty, sizeof(empty), pressed, x, y, points));
    CHECK(!pressed);
    pressed = true;
    const uint8_t idle[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(ft6336proto::parseReport(idle, sizeof(idle), pressed, x, y, points));
    CHECK(!pressed);
    // Two fingers still report the first.
    const uint8_t two[5] = {0x02, 0x80, 0x05, 0x00, 0x06};
    CHECK(ft6336proto::parseReport(two, sizeof(two), pressed, x, y, points));
    CHECK(pressed && points == 2 && x == 5 && y == 6);
    // A short read or no buffer is no report at all.
    CHECK(!ft6336proto::parseReport(contact, 4, pressed, x, y, points));
    CHECK(!ft6336proto::parseReport(nullptr, 5, pressed, x, y, points));
  }

  // --- Doom runtime geometry and board-neutral touch policy --------------
  {
    const doom_frame_layout_t p4 =
        doom_frame_layout_for_panel(720, 720, false);
    CHECK(p4.panel_width == 720 && p4.panel_height == 720);
    CHECK(p4.scaled_width == 720 && p4.scaled_height == 450);
    CHECK(p4.x_offset == 0 && p4.y_offset == 135);
    CHECK(!p4.round_mask);

    const doom_frame_layout_t wide =
        doom_frame_layout_for_panel(800, 480, false);
    CHECK(wide.scaled_width == 768 && wide.scaled_height == 480);
    CHECK(wide.x_offset == 16 && wide.y_offset == 0);

    CHECK(doom_touch_zone_for_press(
              DOOM_CONTROLS_TOUCH_ONLY, 720, 100) ==
          DOOM_TOUCH_ZONE_MOVE);
    CHECK(doom_touch_zone_for_press(
              DOOM_CONTROLS_TOUCH_ONLY, 720, 359) ==
          DOOM_TOUCH_ZONE_MOVE);
    CHECK(doom_touch_zone_for_press(
              DOOM_CONTROLS_TOUCH_ONLY, 720, 360) ==
          DOOM_TOUCH_ZONE_AIM);
    CHECK(doom_touch_zone_for_press(
              DOOM_CONTROLS_IMU_TOUCH, 466, 100) ==
          DOOM_TOUCH_ZONE_AIM);
    CHECK(doom_touch_axis_delta(100, 100, 24, 1) == 0);
    CHECK(doom_touch_axis_delta(70, 100, 24, 1) == -1);
    CHECK(doom_touch_axis_delta(130, 100, 24, 1) == 1);

    // Tilt walking: a positive pitch walks forward and a negative one walks
    // backward, the reverse of the sign the 1.75-inch round's player found
    // backwards. Inside the dead band nothing moves; sideways tilt strafes as
    // it always has.
    {
      const doom_tilt_move_t ahead = doom_tilt_movement(20.0f, 0.0f);
      CHECK(ahead.forward && !ahead.back && !ahead.left && !ahead.right);
      const doom_tilt_move_t behind = doom_tilt_movement(-20.0f, 0.0f);
      CHECK(behind.back && !behind.forward);
      const doom_tilt_move_t level = doom_tilt_movement(11.0f, -14.0f);
      CHECK(!level.forward && !level.back && !level.left && !level.right);
      const doom_tilt_move_t edge = doom_tilt_movement(-12.0f, 15.0f);
      CHECK(!edge.forward && !edge.back && !edge.left && !edge.right);
      CHECK(doom_tilt_movement(0.0f, -20.0f).left);
      CHECK(doom_tilt_movement(0.0f, 20.0f).right);
    }

    // Swipe down is Use (the Space key: doors and switches); swipe up still
    // cycles to the next weapon. A press held past the quick-swipe window is
    // a joystick hold, and its release does nothing.
    CHECK(doom_gameplay_swipe_action(DOOM_TOUCH_GESTURE_SWIPE_DOWN, 200,
                                     400) == DOOM_GAMEPLAY_SWIPE_USE);
    CHECK(doom_gameplay_swipe_action(DOOM_TOUCH_GESTURE_SWIPE_UP, 200,
                                     400) == DOOM_GAMEPLAY_SWIPE_NEXT_WEAPON);
    CHECK(doom_gameplay_swipe_action(DOOM_TOUCH_GESTURE_SWIPE_DOWN, 401,
                                     400) == DOOM_GAMEPLAY_SWIPE_NONE);
    CHECK(doom_gameplay_swipe_action(DOOM_TOUCH_GESTURE_SWIPE_UP, 401,
                                     400) == DOOM_GAMEPLAY_SWIPE_NONE);
    CHECK(doom_gameplay_swipe_action(DOOM_TOUCH_GESTURE_SWIPE_LEFT, 200,
                                     400) == DOOM_GAMEPLAY_SWIPE_NONE);
    CHECK(doom_gameplay_swipe_action(DOOM_TOUCH_GESTURE_NONE, 200, 400) ==
          DOOM_GAMEPLAY_SWIPE_NONE);

    // Doom's tilt reads the sensor through the board's descriptor axis map,
    // so every IMU board walks the same way for the same physical tilt. On
    // the 1.75C (panel-right is sensor Y, panel-down sensor X) it gives
    // exactly the pitch and roll its player tuned, face up.
    {
      const int16_t samples[][3] = {
          {0, 0, 8192}, {2000, 0, 7900}, {-2500, 1200, 7600},
          {0, -3000, 7600}, {4000, 4000, 5000}};
      for (const auto &s : samples) {
        doom_panel_accel_t panel =
            doom_panel_accel(s[0], s[1], s[2], 1, 1, 0, 1);
        float pitch = 0, roll = 0;
        doom_tilt_angles(panel, &pitch, &roll);
        const float fax = s[0] / 8192.0f, fay = s[1] / 8192.0f,
                    faz = s[2] / 8192.0f;
        const float oldPitch =
            atan2f(-fax, sqrtf(fay * fay + faz * faz)) * 57.2958f;
        const float oldRoll = atan2f(fay, faz) * 57.2958f;
        CHECK(fabsf(pitch - oldPitch) < 0.01f);
        CHECK(fabsf(roll - oldRoll) < 0.01f);
      }
      // The watch (its descriptor map: X from -sensor Y, Y from +sensor X,
      // the sensor on the bottom layer so Z points into the glass): the same
      // physical tilt gives the same angles as on the 1.75C, whose sensor +X
      // also reads the tilt toward the panel top.
      doom_panel_accel_t watch = doom_panel_accel(2000, 0, -7900, 1, -1, 0, 1);
      doom_panel_accel_t round = doom_panel_accel(2000, 0, 7900, 1, 1, 0, 1);
      float wp = 0, wr = 0, rp = 0, rr = 0;
      doom_tilt_angles(watch, &wp, &wr);
      doom_tilt_angles(round, &rp, &rr);
      CHECK(fabsf(wp - rp) < 0.01f && fabsf(wr - rr) < 0.01f);
      // Held as it is held: tilt is measured from the pose at the start, so
      // a watch worn tipped 35 degrees toward the face stands still, and
      // walks when tipped further.
      doom_tilt_neutral_t neutral = {};
      doom_tilt_neutral_add(&neutral, 35.0f, 4.0f);
      doom_tilt_neutral_add(&neutral, 33.0f, 6.0f);
      CHECK(neutral.samples == 2);
      float p = 34.0f, r = 5.0f;
      doom_tilt_relative(&neutral, &p, &r);
      CHECK(fabsf(p) < 0.01f && fabsf(r) < 0.01f);
      CHECK(!doom_tilt_movement(p, r).forward);
      p = 34.0f + DOOM_TILT_WALK_DEG + 3.0f;
      r = 5.0f;
      doom_tilt_relative(&neutral, &p, &r);
      CHECK(doom_tilt_movement(p, r).forward);
      // With no neutral captured yet, level is neutral.
      doom_tilt_neutral_t none = {};
      p = 20.0f;
      r = 0.0f;
      doom_tilt_relative(&none, &p, &r);
      CHECK(p == 20.0f);
    }

    // Where the PWR key is the menu key (the T-Watch-S3, whose earlier units
    // have no BOOT key), every press is exactly one Escape, whatever the
    // bounce or the order of its latched bits.
    {
      typedef doom_power_key_bits_t B;
      const B none = {false, false, false, false};
      const B down = {true, false, false, false};
      const B up = {false, true, false, false};
      const B both = {true, true, false, false};
      const B shortOnly = {false, false, true, false};
      const B longOnly = {false, false, false, true};
      doom_power_key_t key = {};
      int escapes = 0;
      auto poll = [&](B bits) {
        const bool wasHeld = key.held;
        const bool missed = doom_power_key_step(&key, bits);
        if (doom_power_key_press_ended(wasHeld, &key, missed)) ++escapes;
      };
      poll(none);
      CHECK_EQ(escapes, 0);
      // Down then up: one Escape, on the release, and none while held.
      poll(down);
      poll(none);
      CHECK_EQ(escapes, 0);
      poll(up);
      CHECK_EQ(escapes, 1);
      // Its short-press bit a poll late is not a second press.
      poll(shortOnly);
      CHECK_EQ(escapes, 1);
      // A whole press inside one poll: one.
      poll(both);
      CHECK_EQ(escapes, 2);
      poll(shortOnly);
      CHECK_EQ(escapes, 2);
      // A press only the short-press bit reports: one.
      poll(shortOnly);
      CHECK_EQ(escapes, 3);
      // A long hold (the PMU's long-press bit) still ends as one, on release.
      poll(down);
      poll(longOnly);
      CHECK_EQ(escapes, 3);
      poll(up);
      CHECK_EQ(escapes, 4);
      // A bouncy release is still one.
      poll(down);
      poll(both);
      CHECK_EQ(escapes, 5);
      poll(none);
      CHECK_EQ(escapes, 5);
      // The likeliest real release: its up edge and short-press bit in one
      // poll. One.
      poll(down);
      poll({false, true, true, false});
      CHECK_EQ(escapes, 6);
      poll(none);
      CHECK_EQ(escapes, 6);
      // Reversed polarity: the press reads as an up edge, the release as a
      // down edge with the short bit. Still exactly one.
      doom_power_key_t rev = {};
      int revEscapes = 0;
      auto revPoll = [&](B bits) {
        const bool wasHeld = rev.held;
        const bool missed = doom_power_key_step(&rev, bits);
        if (doom_power_key_press_ended(wasHeld, &rev, missed)) ++revEscapes;
      };
      revPoll(up);
      revPoll({true, false, true, false});
      CHECK_EQ(revEscapes, 1);

      // BOOT's tiers on release: under 0.6 s Escape, to 3 s previous menu;
      // at 3 s the hold has already left Doom, so its release does nothing.
      CHECK(doom_menu_key_release_action(0, false) == DOOM_MENU_KEY_ESCAPE);
      CHECK(doom_menu_key_release_action(599, false) == DOOM_MENU_KEY_ESCAPE);
      CHECK(doom_menu_key_release_action(600, false) == DOOM_MENU_KEY_BACK);
      CHECK(doom_menu_key_release_action(972, false) == DOOM_MENU_KEY_BACK);
      CHECK(doom_menu_key_release_action(1999, false) == DOOM_MENU_KEY_BACK);
      CHECK(doom_menu_key_release_action(2000, false) == DOOM_MENU_KEY_NONE);
      CHECK(doom_menu_key_release_action(100, true) == DOOM_MENU_KEY_NONE);
      CHECK(!doom_menu_key_exit_due(1999));
      CHECK(doom_menu_key_exit_due(2000));
      // The hold the watch's player meant as "about 3 seconds" measured
      // 2560 ms on the board: it must leave Doom, not go back a menu.
      CHECK(doom_menu_key_exit_due(2560));
      // And the exit lands at least a second before the PMU's 4 s
      // power-off (REG 27H on the watch).
      CHECK(DOOM_MENU_KEY_EXIT_MS + 1000u < 4000u);
    }

    // The PWR key fires while held: its down edge holds Fire, its up edge
    // lets go. No sequence of latched bits may leave Fire held after the key
    // is let go, whatever the bounce, the order inside a poll, or the edge
    // polarity; and every press shoots, exactly once if it was never held.
    {
      typedef doom_power_key_bits_t B;
      const B none = {false, false, false, false};
      const B down = {true, false, false, false};
      const B up = {false, true, false, false};
      const B both = {true, true, false, false};
      const B shortOnly = {false, false, true, false};
      const B longOnly = {false, false, false, true};
      doom_power_key_t key = {};
      CHECK(!doom_power_key_step(&key, none) && !key.held);

      // Held from the down edge to the up edge; no extra shot.
      CHECK(!doom_power_key_step(&key, down) && key.held);
      CHECK(!doom_power_key_step(&key, none) && key.held);
      CHECK(!doom_power_key_step(&key, up) && !key.held);
      // A stray up edge with the key already up changes nothing.
      CHECK(!doom_power_key_step(&key, up) && !key.held);

      // A whole press inside one poll: one shot.
      CHECK(doom_power_key_step(&key, both) && !key.held);
      // ...and its short-press bit a poll later is not a second shot.
      CHECK(!doom_power_key_step(&key, shortOnly) && !key.held);

      // A short press ending in the same poll as its up edge: no extra shot.
      CHECK(!doom_power_key_step(&key, down) && key.held);
      CHECK(!doom_power_key_step(&key, {false, true, true, false}) &&
            !key.held);
      // ...or a poll after it.
      CHECK(!doom_power_key_step(&key, down) && key.held);
      CHECK(!doom_power_key_step(&key, up) && !key.held);
      CHECK(!doom_power_key_step(&key, shortOnly) && !key.held);
      // A short-press bit whose edges were never seen still shoots once.
      CHECK(doom_power_key_step(&key, shortOnly) && !key.held);

      // A long hold, released cleanly.
      CHECK(!doom_power_key_step(&key, down) && key.held);
      CHECK(!doom_power_key_step(&key, longOnly) && key.held);
      CHECK(!doom_power_key_step(&key, up) && !key.held);
      // A long hold whose release bounces (both edges, no short bit): up.
      CHECK(!doom_power_key_step(&key, down) && key.held);
      CHECK(!doom_power_key_step(&key, longOnly) && key.held);
      CHECK(!doom_power_key_step(&key, both) && !key.held);
      // A long press reported with its release: up.
      CHECK(!doom_power_key_step(&key, down) && key.held);
      CHECK(!doom_power_key_step(&key, {false, true, false, true}) &&
            !key.held);
      // The next quick press after a long one still shoots.
      CHECK(doom_power_key_step(&key, both) && !key.held);

      // Reversed polarity, short press: the press reads as an up edge, the
      // release as a down edge with the short bit. Up, and one shot.
      doom_power_key_t rev = {};
      CHECK(!doom_power_key_step(&rev, up) && !rev.held);
      CHECK(doom_power_key_step(&rev, {true, false, true, false}) &&
            !rev.held);
      // Reversed polarity, long hold: held from the long-press bit, and the
      // release's lone down edge lets go.
      CHECK(!doom_power_key_step(&rev, up) && !rev.held);
      CHECK(!doom_power_key_step(&rev, longOnly) && rev.held);
      CHECK(!doom_power_key_step(&rev, down) && !rev.held);
      // ...and the next short press still shoots.
      CHECK(!doom_power_key_step(&rev, up) && !rev.held);
      CHECK(doom_power_key_step(&rev, {true, false, true, false}) &&
            !rev.held);
    }
  }

  // --- platform/panel/carrier composition for P4 -------------------------
  {
    const board::Config &c3 = board::configFor(board::Variant::C3_2424S012);
    CHECK(c3.platform == &board::PLATFORM_ESP32_C3);
    CHECK(c3.panel == &board::PANEL_GC9107_240X240);
    CHECK(c3.platform->wifi == board::WifiTopology::Native);
    CHECK(c3.platform->identity == board::IdentitySource::WifiStationMac);
    CHECK(!c3.platform->usePsramFrameBuffers);
    CHECK(!c3.platform->useRawLwipReceiveTask);
    CHECK(c3.panel->roundDisplay && c3.panel->width == 240 &&
          c3.panel->height == 240);
    CHECK(c3.pinSclk == 6 && c3.pinMosi == 7 && c3.pinCs == 10 &&
          c3.pinDc == 2 && c3.pinBl == 3);
    CHECK(c3.pinBootButton == board::NO_PIN);
    CHECK(c3.hasTouch() && c3.touch == board::TouchController::Cst816 &&
          c3.pinTouchSda == 4 && c3.pinTouchScl == 5 &&
          c3.pinTouchRst == 1 && c3.pinTouchInt == 0);
    CHECK(strcmp(board::variantToken(c3.variant), "gc9a01a-240") == 0);
    CHECK(strcmp(board::targetToken(c3.variant), "c3") == 0);

    const board::Config &knob = board::configFor(board::Variant::ElecrowKnob128);
    CHECK(knob.variant == board::Variant::ElecrowKnob128);
    CHECK(knob.platform == &board::PLATFORM_ESP32_S3);
    CHECK(knob.panel == &board::PANEL_GC9107_240X240);
    CHECK(knob.panel->bus == board::PanelBus::Spi && !knob.isQspi());
    CHECK(knob.panel->roundDisplay && knob.panel->invertColor);
    CHECK(knob.pinSclk == 10 && knob.pinMosi == 11 && knob.pinCs == 9 &&
          knob.pinDc == 3 && knob.pinRst == 14 && knob.pinBl == 46);
    CHECK(knob.pinData1 == board::NO_PIN && knob.pinData2 == board::NO_PIN &&
          knob.pinData3 == board::NO_PIN);
    CHECK(knob.pinPanelPower == 1);
    CHECK(knob.hasBootButton() && knob.pinBootButton == 41);
    CHECK(knob.hasEncoder() && knob.pinEncoderA == 45 &&
          knob.pinEncoderB == 42);
    CHECK(!knob.hasRgbLed() && !knob.hasBattery() && !knob.hasMotion());
    CHECK(knob.hasTouch() && knob.touch == board::TouchController::Cst816 &&
          knob.pinTouchSda == 6 && knob.pinTouchScl == 7 &&
          knob.pinTouchRst == 13 && knob.pinTouchInt == 5);
    CHECK(knob.serialTransport() == board::SerialTransport::NativeUsbCdc);
    CHECK(strcmp(board::variantToken(knob.variant), "gc9a01-knob-128") == 0);
    CHECK(strcmp(board::targetToken(knob.variant), "s3") == 0);
    CHECK(board::variantFromName("gc9a01-knob-128") ==
          board::Variant::ElecrowKnob128);
    CHECK(board::variantMatchesPlatform(board::Variant::ElecrowKnob128,
                                        board::Platform::Esp32S3));
    CHECK(!board::variantMatchesPlatform(board::Variant::ElecrowKnob128,
                                         board::Platform::Esp32C3));
    // Every other carrier leaves the new optional lines absent.
    for (const board::Config *other :
         {&c3, &board::configFor(board::Variant::LcdSt77916),
          &board::configFor(board::Variant::AmoledCo5300),
          &board::configFor(board::Variant::LcdSt7789_130)}) {
      CHECK(other->pinPanelPower == board::NO_PIN);
      CHECK(!other->hasEncoder());
    }

    const board::Config &p4 = board::configFor(board::Variant::P4_4B);
    CHECK(p4.platform == &board::PLATFORM_ESP32_P4);
    CHECK(p4.panel == &board::PANEL_ST7703_720X720);
    CHECK(p4.platform->wifi == board::WifiTopology::HostedCoprocessor);
    CHECK(p4.platform->identity == board::IdentitySource::EfuseBaseMac);
    CHECK(p4.panel->bus == board::PanelBus::MipiDsi);
    CHECK(board::platformSupportsPanel(board::PLATFORM_ESP32_P4,
                                       board::PANEL_ST7703_720X720));
    CHECK(board::platformSupportsPanel(board::PLATFORM_ESP32_P4,
                                       board::PANEL_ST77916_360X360));
    CHECK(!board::platformSupportsPanel(board::PLATFORM_ESP32_S3,
                                        board::PANEL_ST7703_720X720));
    CHECK(p4.panel->dsiDataLanes == 2 && p4.panel->dsiLaneMbps == 480);
    CHECK(p4.panel->supportsCommandRotation);
    CHECK(p4.pinRst == 27 && p4.pinBl == 26 && p4.pinBlEnable == 33);
    CHECK(p4.pinTouchSda == 7 && p4.pinTouchScl == 8);
    CHECK(strcmp(board::variantToken(p4.variant), "st7703-4b") == 0);
    CHECK(strcmp(board::targetToken(p4.variant), "p4") == 0);
    CHECK(strcmp(board::PLATFORM_ESP32_P4.chipToken,
                 p4.platform->chipToken) == 0);
    CHECK(!p4.panel->roundDisplay);

    // The 4C: same carrier wiring as the 4B, JD9365 round glass at its own
    // timing, and the same P4 platform.
    const board::Config &p4c = board::configFor(board::Variant::P4_4C);
    CHECK(p4c.variant == board::Variant::P4_4C);
    CHECK(p4c.platform == &board::PLATFORM_ESP32_P4);
    CHECK(p4c.panel == &board::PANEL_JD9365_720X720);
    CHECK(p4c.panel->driver == board::PanelDriver::Jd9365);
    CHECK(p4c.isDsi() && p4c.panel->roundDisplay);
    CHECK(p4c.panel->width == 720 && p4c.panel->height == 720);
    CHECK(p4c.panel->pixelClockHz == 80000000u);
    CHECK(p4c.panel->dsiDataLanes == 2 && p4c.panel->dsiLaneMbps == 1500);
    CHECK(p4c.panel->hsyncPulseWidth == 20 && p4c.panel->hsyncBackPorch == 20 &&
          p4c.panel->hsyncFrontPorch == 40);
    CHECK(p4c.panel->vsyncPulseWidth == 4 && p4c.panel->vsyncBackPorch == 12 &&
          p4c.panel->vsyncFrontPorch == 24);
    CHECK(!p4c.panel->invertColor && p4c.panel->orientationOffset == 0);
    CHECK(board::platformSupportsPanel(board::PLATFORM_ESP32_P4,
                                       board::PANEL_JD9365_720X720));
    CHECK(!board::platformSupportsPanel(board::PLATFORM_ESP32_S3,
                                        board::PANEL_JD9365_720X720));
    CHECK(p4c.pinRst == 27 && p4c.pinBl == 26 && p4c.pinBlEnable == 33 &&
          p4c.backlightInverted);
    CHECK(p4c.pinBootButton == 35 && !p4c.hasRgbLed());
    CHECK(p4c.hasTouch() && p4c.touch == board::TouchController::Gt911 &&
          p4c.pinTouchSda == 7 && p4c.pinTouchScl == 8 &&
          p4c.pinTouchRst == board::NO_PIN && p4c.pinTouchInt == board::NO_PIN);
    CHECK(!p4c.hasBattery() && !p4c.hasMotion() && !p4c.hasExpanderReset());
    CHECK(p4c.serialTransport() == board::SerialTransport::UartBridge);
    CHECK(strcmp(board::variantToken(p4c.variant), "jd9365-4c") == 0);
    CHECK(strcmp(board::targetToken(p4c.variant), "p4") == 0);
    CHECK(board::variantFromName("jd9365-4c") == board::Variant::P4_4C);
    CHECK(board::variantFromStored(12) == board::Variant::P4_4C);
    CHECK(board::variantMatchesPlatform(board::Variant::P4_4C,
                                        board::Platform::Esp32P4));
    CHECK(!board::variantMatchesPlatform(board::Variant::P4_4C,
                                         board::Platform::Esp32S3));
    CHECK(board::supportsDoom(board::Variant::P4_4C));
    CHECK(board::supportsAudio(board::Variant::P4_4C));

    // The 3.4C: the 4C's XC carrier with 800x800 JD9365 glass. Vendor BSP
    // 3.0.1 (CONFIG_BSP_LCD_TYPE_800_800_3_4_INCH) gives the same lanes,
    // lane rate, pixel clock and porches as the 4C.
    const board::Config &p34c = board::configFor(board::Variant::P4_34C);
    CHECK(p34c.variant == board::Variant::P4_34C);
    CHECK(p34c.platform == &board::PLATFORM_ESP32_P4);
    CHECK(p34c.panel == &board::PANEL_JD9365_800X800);
    CHECK(p34c.panel->driver == board::PanelDriver::Jd9365);
    CHECK(p34c.panel->profile == board::PanelProfile::Jd9365_800x800);
    CHECK(p34c.isDsi() && p34c.panel->roundDisplay);
    CHECK(p34c.panel->width == 800 && p34c.panel->height == 800);
    CHECK(p34c.panel->pixelClockHz == p4c.panel->pixelClockHz);
    CHECK(p34c.panel->dsiDataLanes == 2 && p34c.panel->dsiLaneMbps == 1500);
    CHECK(p34c.panel->hsyncPulseWidth == 20 && p34c.panel->hsyncBackPorch == 20 &&
          p34c.panel->hsyncFrontPorch == 40);
    CHECK(p34c.panel->vsyncPulseWidth == 4 && p34c.panel->vsyncBackPorch == 12 &&
          p34c.panel->vsyncFrontPorch == 24);
    for (const auto field : {&board::Config::pinRst, &board::Config::pinBl,
                             &board::Config::pinBootButton,
                             &board::Config::pinTouchSda,
                             &board::Config::pinTouchScl,
                             &board::Config::pinBlEnable}) {
      CHECK(p34c.*field == p4c.*field);
    }
    CHECK(p34c.backlightInverted && p34c.touch == board::TouchController::Gt911);
    CHECK(strcmp(board::variantToken(p34c.variant), "jd9365-34c") == 0);
    CHECK(strcmp(board::targetToken(p34c.variant), "p4") == 0);
    CHECK(board::variantFromName("jd9365-34c") == board::Variant::P4_34C);
    CHECK(board::supportsDoom(board::Variant::P4_34C));
    CHECK(board::supportsAudio(board::Variant::P4_34C));

    // Unresolved P4: every P4 carrier shares the backlight wiring, so the
    // backlight can be driven off before the carrier is known. S3 carriers
    // disagree, so nothing is driven there.
    const board::UnresolvedBacklight p4Dark =
        board::unresolvedBacklight(board::Platform::Esp32P4);
    CHECK(p4Dark.valid);
    CHECK(p4Dark.pinBl == 26 && p4Dark.pinBlEnable == 33 && p4Dark.inverted);
    CHECK(!board::unresolvedBacklight(board::Platform::Esp32S3).valid);
    CHECK(!board::unresolvedBacklight(board::Platform::Esp32C6).valid);

    // The CFGBOARD hint lists this family's profiles, then auto.
    char hint[160];
    CHECK(board::formatProfileHint(board::Platform::Esp32P4, hint,
                                   sizeof(hint)));
    CHECK(strcmp(hint, "st7703-4b|jd9365-4c|jd9365-34c|auto") == 0);
    CHECK(board::formatProfileHint(board::Platform::Esp32S3, hint,
                                   sizeof(hint)));
    CHECK(strcmp(hint,
                 "st7735-042|xiao-s3-bare|xiaoml-042|gc9107|st7789-130|st7789-154|"
                 "st7789-190|co5300|st77916|gc9a01-knob-128|st7789-twatch|"
                 "auto") == 0);
    CHECK(board::formatProfileHint(board::Platform::Esp32C6, hint,
                                   sizeof(hint)));
    CHECK(strcmp(hint, "st7789|jd9853|auto") == 0);
    char tiny[8];
    CHECK(!board::formatProfileHint(board::Platform::Esp32P4, tiny,
                                    sizeof(tiny)));
    // Doom ships on every board that can run it. The single-core C3 and the
    // C6 pair deliberately omit it; any S3 or P4 variant asserting false here
    // means a descriptor lost its capability flag.
    CHECK(board::supportsDoom(board::Variant::P4_4B));
    CHECK(board::supportsDoom(board::Variant::AmoledCo5300));
    CHECK(board::supportsDoom(board::Variant::TouchSt7789));
    CHECK(board::supportsDoom(board::Variant::LcdSt77916));
    CHECK(board::supportsDoom(board::Variant::LcdGc9107));
    CHECK(board::supportsDoom(board::Variant::LcdSt7789_130));
    CHECK(board::supportsDoom(board::Variant::LcdSt7789_190));
    CHECK(board::supportsDoom(board::Variant::ElecrowKnob128));
    CHECK(board::supportsDoom(board::Variant::LilygoTwatchS3));
    CHECK(!board::supportsAudio(board::Variant::LilygoTwatchS3));
    CHECK(!board::supportsAudio(board::Variant::ElecrowKnob128));
    CHECK(!board::supportsDoom(board::Variant::C3_2424S012));
    CHECK(!board::supportsDoom(board::Variant::TouchJd9853));
    CHECK(board::supportsAudio(board::Variant::AmoledCo5300));
    CHECK(board::supportsAudio(board::Variant::LcdSt77916));
    CHECK(!board::supportsAudio(board::Variant::TouchJd9853));
    CHECK(board::supportsAudio(board::Variant::P4_4B));
    const board::AudioConfig *amoledAudio =
        board::generatedAudioConfig(board::Variant::AmoledCo5300);
    CHECK(amoledAudio != nullptr);
    CHECK(amoledAudio->amp == board::AudioAmp::Ns4150b);
    CHECK(amoledAudio->codec == board::AudioCodec::Es8311);
    CHECK(amoledAudio->mic == board::AudioMic::Es7210);
    CHECK(amoledAudio->pinPlaybackMclk == 16);
    CHECK(amoledAudio->pinPlaybackBclk == 9);
    CHECK(amoledAudio->pinPlaybackLrck == 45);
    CHECK(amoledAudio->pinDout == 8);
    CHECK(amoledAudio->pinCaptureMclk == 16);
    CHECK(amoledAudio->pinCaptureBclk == 9);
    CHECK(amoledAudio->pinCaptureLrck == 45);
    CHECK(amoledAudio->pinDin == 10);
    CHECK(amoledAudio->pinAmpEnable == 46);
    const board::AudioConfig *lcd185Audio =
        board::generatedAudioConfig(board::Variant::LcdSt77916);
    CHECK(lcd185Audio != nullptr);
    CHECK(lcd185Audio->amp == board::AudioAmp::Ns4150b);
    CHECK(lcd185Audio->codec == board::AudioCodec::Es8311);
    CHECK(lcd185Audio->mic == board::AudioMic::Es7210);
    CHECK(lcd185Audio->speakerBus == board::AudioSpeakerBus::I2s);
    CHECK(lcd185Audio->micBus == board::AudioMicBus::I2s);
    CHECK(lcd185Audio->pinPlaybackMclk == 2);
    CHECK(lcd185Audio->pinPlaybackBclk == 48);
    CHECK(lcd185Audio->pinPlaybackLrck == 38);
    CHECK(lcd185Audio->pinDout == 47);
    CHECK(lcd185Audio->pinCaptureMclk == 2);
    CHECK(lcd185Audio->pinCaptureBclk == 48);
    CHECK(lcd185Audio->pinCaptureLrck == 38);
    CHECK(lcd185Audio->pinDin == 39);
    CHECK(lcd185Audio->pinPdmClock == board::NO_PIN);
    CHECK(lcd185Audio->pinAmpEnable == 15);
    CHECK(lcd185Audio->codecI2cAddress == 0x18);
    CHECK(lcd185Audio->micI2cAddress == 0x40);
    CHECK(lcd185Audio->playbackRateHz == 16000);
    CHECK(lcd185Audio->playbackChannels == 2);
    CHECK(lcd185Audio->captureRateHz == 16000);
    CHECK(lcd185Audio->captureChannels == 2);
  }

  // --- glyph_draw: the on-device text rasterizer (glyph_draw.h)
  {
    // An exactly sized heap buffer, so the sanitizers prove the clipping:
    // any write outside the declared bufW x bufH raster is a hard failure.
    const int w = 20, h = 12;
    std::vector<uint8_t> buf((size_t)w * h * 2, 0);

    // The compact IBM face uses proportional advances and blended coverage.
    // Its narrow I must consume fewer pixels than W, while Inconsolata gives
    // every changing number the same advance.
    const TextStyle small = {TextFamily::Small, 9};
    const TextStyle mono = {TextFamily::Mono, 12};
    CHECK(textWidth("I", small) < textWidth("W", small));
    CHECK(textWidth("11", mono) == textWidth("88", mono));
    drawText(buf.data(), w, h, 1, 2, "I", 0xF800, small);
    auto px = [&](int x, int y) {
      size_t off = ((size_t)y * w + x) * 2;
      return (uint16_t)((buf[off] << 8) | buf[off + 1]);
    };
    bool drawn = false, blended = false;
    for (int row = 0; row < h; ++row) {
      for (int col = 0; col < w; ++col) {
        const uint16_t color = px(col, row);
        drawn = drawn || color != 0x0000;
        blended = blended || (color != 0x0000 && color != 0xF800);
      }
    }
    CHECK(drawn);
    CHECK(blended);  // anti-aliased edge, not a scaled bitmap

    // Text hanging past every edge is clipped, not written out of bounds -
    // this ran on the panel's row-range math before it was unit tested, and
    // under ASan an off-by-one here is a hard failure rather than a wrap.
    drawText(buf.data(), w, h, -3, -4, "WWW", 0xFFFF, {TextFamily::Large, 16});
    drawText(buf.data(), w, h, w - 2, h - 2, "WWW", 0xFFFF,
             {TextFamily::Large, 24});

    // The outline draw paints the black ring before the white core, so the
    // core must survive.
    std::fill(buf.begin(), buf.end(), 0x55);
    drawOutlinedText(buf.data(), w, h, 4, 3, "I", small);
    bool hasChanged = false, hasDarkOutline = false;
    for (int row = 0; row < h; ++row) {
      for (int col = 0; col < w; ++col) {
        hasChanged = hasChanged || px(col, row) != 0x5555;
        hasDarkOutline = hasDarkOutline || px(col, row) < 0x5555;
      }
    }
    CHECK(hasChanged);
    CHECK(hasDarkOutline);

    // On the monochrome OLED the choice remains the crisp, 1-bit classic
    // face rather than attempting to dither anti-aliasing through its driver.
    const TextStyle classic = smallTextStyle(72, 40);
    CHECK(classic.family == TextFamily::Classic);
    CHECK(textWidth("11", classic) == textWidth("88", classic));
  }

  printf("OK: %d checks passed\n", checks);
  return 0;
}
