//
//  ALSRegs.hpp
//  SMCLightSensor
//
//  Pure register / lux conversion logic for the Hi10 Max real ALS candidates:
//    - Capella CPLM3218 / CM3218x on I2C3 0x10 (Linux cm32181.c semantics)
//    - Sensortek STK3311 on I2C2 0x48 (Linux stk3310.c semantics)
//
//  This header intentionally has no IOKit / VirtualSMC dependencies so the
//  exact same code can be compiled by the kernel target and by host tests.
//

#ifndef ALSRegs_hpp
#define ALSRegs_hpp

#include <stdint.h>
#include <stddef.h>

namespace als {

enum class BusResult : int32_t {
	Ok = 0,
	NoResponse = 1,
	BusNotReady = -1,
	TransferError = -2,
};

struct I2CBus {
	void *ctx {nullptr};
	BusResult (*writeRead)(void *ctx, uint8_t addr, const uint8_t *writeBuf,
		uint16_t writeLen, uint8_t *readBuf, uint16_t readLen) {nullptr};
	BusResult (*write)(void *ctx, uint8_t addr, const uint8_t *data,
		uint16_t length) {nullptr};
};

enum class Status : uint8_t {
	Ok = 0,
	NoResponse,
	IdMismatch,
	BusNotReady,
	ReadFailed,
	WriteFailed,
	InvalidConfig,
};

static inline const char *statusName(Status s) {
	switch (s) {
	case Status::Ok:
		return "ok";
	case Status::NoResponse:
		return "no-response";
	case Status::IdMismatch:
		return "id-mismatch";
	case Status::BusNotReady:
		return "bus-not-ready";
	case Status::ReadFailed:
		return "read-failed";
	case Status::WriteFailed:
		return "write-failed";
	case Status::InvalidConfig:
		return "invalid-config";
	default:
		return "unknown";
	}
}

static inline Status statusFromBus(BusResult br, Status fallback) {
	switch (br) {
	case BusResult::Ok:
		return Status::Ok;
	case BusResult::NoResponse:
		return Status::NoResponse;
	case BusResult::BusNotReady:
		return Status::BusNotReady;
	default:
		return fallback;
	}
}

static inline uint16_t readLe16(const uint8_t *p) {
	return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

static inline uint16_t readBe16(const uint8_t *p) {
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

// ---------------------------------------------------------------------------
// Linux cm32181.c tables / helpers (Capella CPLM3218 / CM3218x)
// ---------------------------------------------------------------------------

static constexpr uint8_t kCm32181Address = 0x10;

enum CmFamily : uint8_t {
	kCmFamily3218 = 0,   // ID 0x18
	kCmFamily32181 = 1,  // ID 0x81 / 0x82 / 0x83
};

static inline bool cm3218IdSupported(uint8_t id) {
	return id == 0x18 || id == 0x81 || id == 0x82 || id == 0x83;
}

static inline CmFamily cm3218Family(uint8_t id) {
	return id == 0x18 ? kCmFamily3218 : kCmFamily32181;
}

static inline const char *cm3218IdName(uint8_t id) {
	switch (id) {
	case 0x18:
		return "CM3218";
	case 0x81:
		return "CM32181";
	case 0x82:
		return "CM32182";
	case 0x83:
		return "CM32183";
	default:
		return "unknown";
	}
}

static inline bool cm32181ItFromCmd(uint8_t id, uint16_t cmd, uint32_t &itUs) {
	const uint8_t bits = static_cast<uint8_t>((cmd >> 6) & 0x0F);
	if (cm3218Family(id) == kCmFamily3218) {
		// Linux cm3218_als_it_bits: {0,1,2,3} -> {100,200,400,800} ms
		static const uint32_t values[4] = {100000, 200000, 400000, 800000};
		if (bits <= 3) {
			itUs = values[bits];
			return true;
		}
		return false;
	}
	// Linux cm32181_als_it_bits: {12,8,0,1,2,3} -> {25,50,100,200,400,800} ms
	switch (bits) {
	case 12:
		itUs = 25000;
		return true;
	case 8:
		itUs = 50000;
		return true;
	case 0:
		itUs = 100000;
		return true;
	case 1:
		itUs = 200000;
		return true;
	case 2:
		itUs = 400000;
		return true;
	case 3:
		itUs = 800000;
		return true;
	default:
		return false;
	}
}

/**
 * Linux cm32181_get_lux() equivalent.
 *
 * Linux:
 *   lux = lux_per_bit * lux_per_bit_base_it / als_it
 *   lux *= raw
 *   lux *= calibscale
 *   lux /= 100000
 *   lux /= 100000
 *   clamp to 0xFFFF
 */
static inline uint32_t cm32181Lux(uint32_t luxPerBit, uint32_t baseItUs,
	uint32_t alsItUs, uint32_t raw, uint32_t calibScale) {
	if (alsItUs == 0)
		return 0;
#if defined(__SIZEOF_INT128__) && !defined(ALS_FORCE_PORTABLE_MATH)
	unsigned __int128 v = static_cast<unsigned __int128>(luxPerBit) * baseItUs;
	v /= alsItUs;
	v *= raw;
	v *= calibScale;
	v /= 100000ULL;
	v /= 100000ULL;
	if (v > 0xFFFFULL)
		return 0xFFFF;
	return static_cast<uint32_t>(v);
#else
	// Portable 64-bit path. Uses a quotient/remainder split so the result is
	// identical to floor(a * calibscale / 100000) for all sane CPM inputs.
	uint64_t a = static_cast<uint64_t>(luxPerBit) * baseItUs;
	a /= alsItUs;
	a *= raw; // <= 1e7 * 8e5 / 25000 * 65535 = 2.1e13
	const uint64_t q = a / 100000ULL;
	const uint64_t r = a % 100000ULL;
	uint64_t v = q * calibScale + (r * calibScale) / 100000ULL;
	v /= 100000ULL;
	if (v > 0xFFFFULL)
		return 0xFFFF;
	return static_cast<uint32_t>(v);
#endif
}

static constexpr uint32_t kCmCalibScaleDefault = 100000;
static constexpr uint32_t kCmLuxPerBitDefault = 500;
static constexpr uint32_t kCmLuxPerBitBaseItDefault = 800000;
static constexpr uint32_t kCmParamMax = 10000000; // sanity cap for ACPI CPM params

class CM32181 {
public:
	void init(I2CBus inBus, uint8_t inAddress = kCm32181Address) {
		bus = inBus;
		address = inAddress;
		id = 0;
		confRegs[0] = 0x0800; // SM=01, IT=00 (Linux default)
		confRegs[1] = 0;
		confRegs[2] = 0;
		confRegs[3] = 0;
		confBitmap = 0x01;
		luxPerBit = kCmLuxPerBitDefault;
		calibScale = kCmCalibScaleDefault;
		baseItUs = kCmLuxPerBitBaseItDefault;
		cpm1Calib = false;
		activeCmd = 0x0800;
		activeItUs = 100000;
		ready = false;
		lastStatus = Status::Ok;
	}

	uint8_t getAddress() const { return address; }
	uint8_t getChipId() const { return id; }
	uint16_t getActiveCmd() const { return activeCmd; }
	uint32_t getActiveItUs() const { return activeItUs; }
	uint32_t getLuxPerBit() const { return luxPerBit; }
	uint32_t getCalibScale() const { return calibScale; }
	uint32_t getBaseItUs() const { return baseItUs; }
	uint8_t getConfBitmap() const { return confBitmap; }
	bool isReady() const { return ready; }
	Status lastStatus {Status::Ok};

	// Read ID register 0x07 and reset calibration defaults. No writes.
	bool probe() {
		ready = false;
		lastStatus = Status::Ok;
		if (!bus.writeRead || !bus.write || !bus.ctx) {
			lastStatus = Status::BusNotReady;
			return false;
		}
		uint8_t ident[2] = {0, 0};
		BusResult br = readRegs(kRegId, ident, 2);
		if (br != BusResult::Ok) {
			lastStatus = statusFromBus(br, Status::ReadFailed);
			return false;
		}
		const uint8_t low = ident[0];
		if (!cm3218IdSupported(low)) {
			id = low;
			lastStatus = Status::IdMismatch;
			return false;
		}
		id = low;
		confRegs[0] = 0x0800;
		confRegs[1] = 0;
		confRegs[2] = 0;
		confRegs[3] = 0;
		confBitmap = 0x01;
		luxPerBit = kCmLuxPerBitDefault;
		calibScale = kCmCalibScaleDefault;
		baseItUs = kCmLuxPerBitBaseItDefault;
		cpm1Calib = false;
		activeCmd = 0x0800;
		activeItUs = 100000;
		lastStatus = Status::Ok;
		return true;
	}

	// Linux cm32181_acpi_parse_cpm_tables(): CPM0 header size 3, up to 4 conf regs.
	bool applyCPM0(const uint64_t *values, int count) {
		if (!values || count <= 3)
			return false;
		int n = count - 3;
		if (n > 4)
			n = 4;
		uint64_t rawBitmap = values[2];
		uint8_t bitmap = static_cast<uint8_t>(rawBitmap & ((1ULL << n) - 1ULL));
		for (int i = 0; i < n; i++) {
			if (bitmap & (1u << i))
				confRegs[i] = static_cast<uint16_t>(values[3 + i] & 0xFFFFULL);
		}
		confBitmap = bitmap;
		return true;
	}

	// Linux CPM1: {lux_per_bit, calibscale, resolution}. Resolution is ignored
	// just like Linux, which uses 100000 for both divisors.
	bool applyCPM1(const uint64_t *values, int count) {
		if (!values || count != 3)
			return false;
		uint64_t lpb = values[0];
		uint64_t cal = values[1];
		if (lpb > kCmParamMax)
			lpb = kCmParamMax;
		if (cal > kCmParamMax)
			cal = kCmParamMax;
		luxPerBit = static_cast<uint32_t>(lpb);
		if (cal == kCmCalibScaleDefault) {
			calibScale = kCmCalibScaleDefault;
			cpm1Calib = false;
			return true;
		}
		calibScale = static_cast<uint32_t>(cal);
		cpm1Calib = true;
		return true;
	}

	// Validate final CMD, write CPM0-selected config registers, verify CMD readback.
	bool start() {
		ready = false;
		lastStatus = Status::Ok;
		if (!bus.writeRead || !bus.write || !bus.ctx) {
			lastStatus = Status::BusNotReady;
			return false;
		}
		uint32_t intendedIt = 0;
		if (!cm32181ItFromCmd(id, confRegs[0], intendedIt)) {
			lastStatus = Status::InvalidConfig;
			return false;
		}
		for (int i = 0; i < 4; i++) {
			if (!(confBitmap & (1u << i)))
				continue;
			uint8_t payload[3];
			payload[0] = static_cast<uint8_t>(i);
			payload[1] = static_cast<uint8_t>(confRegs[i] & 0xFF);
			payload[2] = static_cast<uint8_t>(confRegs[i] >> 8);
			BusResult br = bus.write(bus.ctx, address, payload, 3);
			if (br != BusResult::Ok) {
				lastStatus = statusFromBus(br, Status::WriteFailed);
				return false;
			}
		}
		uint8_t readback[2] = {0, 0};
		BusResult br = readRegs(kRegCmd, readback, 2);
		if (br != BusResult::Ok) {
			lastStatus = statusFromBus(br, Status::ReadFailed);
			return false;
		}
		activeCmd = readLe16(readback);
		uint32_t activeIt = 0;
		if (!cm32181ItFromCmd(id, activeCmd, activeIt)) {
			lastStatus = Status::InvalidConfig;
			return false;
		}
		activeItUs = activeIt;
		if (cpm1Calib)
			baseItUs = activeItUs; // Linux: CPM1 lux_per_bit is for current IT
		ready = true;
		return true;
	}

	bool read(uint16_t &rawOut, uint32_t &luxOut) {
		if (!ready) {
			lastStatus = Status::InvalidConfig;
			return false;
		}
		uint8_t data[2] = {0, 0};
		BusResult br = readRegs(kRegAls, data, 2);
		if (br != BusResult::Ok) {
			lastStatus = statusFromBus(br, Status::ReadFailed);
			return false;
		}
		const uint16_t raw = readLe16(data);
		rawOut = raw;
		luxOut = cm32181Lux(luxPerBit, baseItUs, activeItUs, raw, calibScale);
		lastStatus = Status::Ok;
		return true;
	}

	bool readLux(uint32_t &luxOut) {
		uint16_t raw = 0;
		return read(raw, luxOut);
	}

private:
	static constexpr uint8_t kRegCmd = 0x00;
	static constexpr uint8_t kRegAls = 0x04;
	static constexpr uint8_t kRegId = 0x07;

	BusResult readRegs(uint8_t reg, uint8_t *buf, uint16_t len) {
		uint8_t cmd = reg;
		return bus.writeRead(bus.ctx, address, &cmd, 1, buf, len);
	}

	I2CBus bus {};
	uint8_t address {kCm32181Address};
	uint8_t id {0};
	uint16_t confRegs[4] {0x0800, 0, 0, 0};
	uint8_t confBitmap {0x01};
	uint32_t luxPerBit {kCmLuxPerBitDefault};
	uint32_t calibScale {kCmCalibScaleDefault};
	uint32_t baseItUs {kCmLuxPerBitBaseItDefault};
	uint16_t activeCmd {0x0800};
	uint32_t activeItUs {100000};
	bool cpm1Calib {false};
	bool ready {false};
};

// ---------------------------------------------------------------------------
// Linux stk3310.c tables / helpers (Sensortek STK3311)
// ---------------------------------------------------------------------------

static constexpr uint8_t kStk3310Address = 0x48;

static inline bool stk3310IdSupported(uint8_t id) {
	switch (id) {
	case 0x31: // STK3013
	case 0x13: // STK3310
	case 0x1D: // STK3311
	case 0x15: // STK3311A
	case 0x1E: // STK3311S34
	case 0x12: // STK3311X
	case 0x5E: // STK3331A
	case 0x51: // STK3335
	case 0x5F: // STK3337
	case 0x95: // STK36C61
		return true;
	default:
		return false;
	}
}

static inline const char *stk3310IdName(uint8_t id) {
	switch (id) {
	case 0x31:
		return "STK3013";
	case 0x13:
		return "STK3310";
	case 0x1D:
		return "STK3311";
	case 0x15:
		return "STK3311A";
	case 0x1E:
		return "STK3311S34";
	case 0x12:
		return "STK3311X";
	case 0x5E:
		return "STK3331A";
	case 0x51:
		return "STK3335";
	case 0x5F:
		return "STK3337";
	case 0x95:
		return "STK36C61";
	default:
		return "unknown";
	}
}

// Linux stk3310_scale_table: lux/count at the reference integration time
// (IT index 0 = 0.000185 s); values in micro-lux per count.
static constexpr uint32_t kStkScaleMicroLux[4] = {6400000, 1600000, 400000, 100000};

// Linux stk3310_it_table in microseconds.
static constexpr uint32_t kStkItUs[16] = {
	185, 370, 741, 1480, 2960, 5920, 11840, 23680,
	47360, 94720, 189440, 378880, 757760, 1515520, 3031040, 6062080
};

/**
 * Convert STK3311 ALS raw (big-endian 16-bit) to lux using the Linux gain
 * scale table and integration time table:
 *   lux = raw * scale[gain] * IT_ref / IT_current
 * where IT_ref is IT index 0 (0.185 ms), the reference the scale table is
 * calibrated for.
 */
static inline uint32_t stk3310Lux(uint16_t raw, uint8_t gainIdx, uint8_t itIdx) {
	const uint32_t scale = kStkScaleMicroLux[gainIdx & 0x03];
	const uint32_t itUs = kStkItUs[itIdx & 0x0F];
	uint64_t v = static_cast<uint64_t>(raw) * scale * kStkItUs[0];
	v /= itUs;
	v /= 1000000ULL;
	if (v > 0xFFFFULL)
		return 0xFFFF;
	return static_cast<uint32_t>(v);
}

class STK3310 {
public:
	void init(I2CBus inBus, uint8_t inAddress = kStk3310Address) {
		bus = inBus;
		address = inAddress;
		id = 0;
		state = 0;
		alsCtrl = 0;
		gainIdx = 0;
		itIdx = 0;
		ready = false;
		lastStatus = Status::Ok;
	}

	uint8_t getAddress() const { return address; }
	uint8_t getChipId() const { return id; }
	uint8_t getState() const { return state; }
	uint8_t getAlsCtrl() const { return alsCtrl; }
	uint8_t getGainIdx() const { return gainIdx; }
	uint8_t getItIdx() const { return itIdx; }
	bool isReady() const { return ready; }
	Status lastStatus {Status::Ok};

	// Read ID register 0x3E. No writes.
	bool probe() {
		ready = false;
		lastStatus = Status::Ok;
		if (!bus.writeRead || !bus.write || !bus.ctx) {
			lastStatus = Status::BusNotReady;
			return false;
		}
		uint8_t ident = 0;
		BusResult br = readRegs(kRegId, &ident, 1);
		if (br != BusResult::Ok) {
			lastStatus = statusFromBus(br, Status::ReadFailed);
			return false;
		}
		id = ident;
		if (!stk3310IdSupported(id)) {
			lastStatus = Status::IdMismatch;
			return false;
		}
		lastStatus = Status::Ok;
		return true;
	}

	// Linux stk3310_init(): enable ALS+PS (STATE=0x03) with read-modify-write,
	// verify readback, then read ALSCTRL for the current gain / integration time.
	bool start() {
		ready = false;
		lastStatus = Status::Ok;
		if (!bus.writeRead || !bus.write || !bus.ctx) {
			lastStatus = Status::BusNotReady;
			return false;
		}
		uint8_t oldState = 0;
		BusResult br = readRegs(kRegState, &oldState, 1);
		if (br != BusResult::Ok) {
			lastStatus = statusFromBus(br, Status::ReadFailed);
			return false;
		}
		const uint8_t newState = static_cast<uint8_t>((oldState & ~0x07u) | 0x03u);
		uint8_t writeBuf[2] = {kRegState, newState};
		br = bus.write(bus.ctx, address, writeBuf, 2);
		if (br != BusResult::Ok) {
			lastStatus = statusFromBus(br, Status::WriteFailed);
			return false;
		}
		uint8_t readback = 0;
		br = readRegs(kRegState, &readback, 1);
		if (br != BusResult::Ok) {
			lastStatus = statusFromBus(br, Status::ReadFailed);
			return false;
		}
		state = readback;
		if ((state & 0x07u) != 0x03u) {
			lastStatus = Status::InvalidConfig;
			return false;
		}
		uint8_t ctrl = 0;
		br = readRegs(kRegAlsCtrl, &ctrl, 1);
		if (br != BusResult::Ok) {
			lastStatus = statusFromBus(br, Status::ReadFailed);
			return false;
		}
		alsCtrl = ctrl;
		gainIdx = static_cast<uint8_t>((ctrl >> 4) & 0x03u);
		itIdx = static_cast<uint8_t>(ctrl & 0x0Fu);
		ready = true;
		return true;
	}

	bool read(uint16_t &rawOut, uint32_t &luxOut) {
		if (!ready) {
			lastStatus = Status::InvalidConfig;
			return false;
		}
		uint8_t data[2] = {0, 0};
		BusResult br = readRegs(kRegAlsData, data, 2);
		if (br != BusResult::Ok) {
			lastStatus = statusFromBus(br, Status::ReadFailed);
			return false;
		}
		const uint16_t raw = readBe16(data);
		rawOut = raw;
		luxOut = stk3310Lux(raw, gainIdx, itIdx);
		lastStatus = Status::Ok;
		return true;
	}

	bool readLux(uint32_t &luxOut) {
		uint16_t raw = 0;
		return read(raw, luxOut);
	}

private:
	static constexpr uint8_t kRegState = 0x00;
	static constexpr uint8_t kRegAlsCtrl = 0x02;
	static constexpr uint8_t kRegAlsData = 0x13;
	static constexpr uint8_t kRegId = 0x3E;

	BusResult readRegs(uint8_t reg, uint8_t *buf, uint16_t len) {
		uint8_t cmd = reg;
		return bus.writeRead(bus.ctx, address, &cmd, 1, buf, len);
	}

	I2CBus bus {};
	uint8_t address {kStk3310Address};
	uint8_t id {0};
	uint8_t state {0};
	uint8_t alsCtrl {0};
	uint8_t gainIdx {0};
	uint8_t itIdx {0};
	bool ready {false};
};

// SMCAmbientLightValue::Value (see AmbientLightValue.hpp) packing helpers used
// by tests and documentation. The kernel code in AmbientLightValue.cpp already
// implements exactly this layout; it is left unchanged.
static inline uint32_t smcRoomLux(uint32_t lux) {
	return lux << 14;
}

} // namespace als

#endif /* ALSRegs_hpp */
