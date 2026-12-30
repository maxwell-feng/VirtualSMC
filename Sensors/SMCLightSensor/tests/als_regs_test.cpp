//
//  als_regs_test.cpp
//  Host-side unit tests for Sensors/SMCLightSensor/ALSRegs.hpp
//
//  Includes mock I2C devices for CM3218 / STK3311 and fixture-based lux
//  checks shared with the local reference test.
//
//  Build (CI):
//    g++ -std=c++17 -Wall -Wextra -Werror -O2 \
//        -I Sensors/SMCLightSensor \
//        -DALS_TEST_FIXTURE_DIR=\"$PWD/Sensors/SMCLightSensor/tests\" \
//        Sensors/SMCLightSensor/tests/als_regs_test.cpp -o /tmp/als_regs_test
//

#include "ALSRegs.hpp"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <utility>

static int gChecks = 0;
static int gFails = 0;

#define CHECK(cond) do { \
	gChecks++; \
	if (!(cond)) { \
		gFails++; \
		std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

#define CHECK_EQ_U32(actual, expected) do { \
	gChecks++; \
	unsigned long long _a = (unsigned long long)(actual); \
	unsigned long long _e = (unsigned long long)(expected); \
	if (_a != _e) { \
		gFails++; \
		std::printf("FAIL %s:%d: %s=%llu expected=%llu\n", __FILE__, __LINE__, #actual, _a, _e); \
	} \
} while (0)

namespace {

std::vector<std::string> splitCsv(const std::string &line) {
	std::vector<std::string> out;
	std::string cur;
	for (char c : line) {
		if (c == ',') {
			out.push_back(cur);
			cur.clear();
		} else if (c != '\r' && c != '\n') {
			cur.push_back(c);
		}
	}
	out.push_back(cur);
	return out;
}

bool loadCsv(const std::string &path, std::vector<std::vector<std::string>> &rows) {
	std::ifstream f(path);
	if (!f) {
		std::printf("FAIL cannot open fixture %s\n", path.c_str());
		gFails++;
		return false;
	}
	std::string line;
	while (std::getline(f, line)) {
		if (line.empty() || line[0] == '#')
			continue;
		rows.push_back(splitCsv(line));
	}
	return true;
}

unsigned long long parseNum(const std::string &s) {
	return std::stoull(s, nullptr, 0);
}

std::string fixtureDir() {
#ifdef ALS_TEST_FIXTURE_DIR
	return std::string(ALS_TEST_FIXTURE_DIR);
#else
	return std::string("Sensors/SMCLightSensor/tests");
#endif
}

// ---------------------------------------------------------------------------
// Mock CM3218x device
// ---------------------------------------------------------------------------

struct CmMock {
	uint8_t idLo {0x18};
	uint8_t idHi {0x00};
	uint16_t regs[4] {0, 0, 0, 0};
	uint16_t als {0};
	bool nack {false};
	bool notReady {false};
	als::BusResult writeResult {als::BusResult::Ok};
	bool alsReadFails {false};
	bool overrideCmdReadback {false};
	uint16_t cmdReadback {0};
	int writes {0};
	std::vector<std::pair<uint8_t, uint16_t>> writeLog;
};

als::BusResult cmRead(void *ctx, uint8_t addr, const uint8_t *w, uint16_t wlen, uint8_t *r, uint16_t rlen) {
	auto *m = static_cast<CmMock *>(ctx);
	if (m->notReady)
		return als::BusResult::BusNotReady;
	if (addr != als::kCm32181Address || m->nack)
		return als::BusResult::NoResponse;
	if (!w || wlen < 1 || !r || rlen < 1)
		return als::BusResult::TransferError;
	const uint8_t reg = w[0];
	switch (reg) {
	case 0x07:
		if (rlen < 2)
			return als::BusResult::TransferError;
		r[0] = m->idLo;
		r[1] = m->idHi;
		return als::BusResult::Ok;
	case 0x04:
		if (m->alsReadFails)
			return als::BusResult::NoResponse;
		if (rlen < 2)
			return als::BusResult::TransferError;
		r[0] = static_cast<uint8_t>(m->als & 0xFF);
		r[1] = static_cast<uint8_t>((m->als >> 8) & 0xFF);
		return als::BusResult::Ok;
	case 0x00:
	case 0x01:
	case 0x02:
	case 0x03: {
		if (rlen < 2)
			return als::BusResult::TransferError;
		uint16_t v = m->regs[reg];
		if (reg == 0x00 && m->overrideCmdReadback)
			v = m->cmdReadback;
		r[0] = static_cast<uint8_t>(v & 0xFF);
		r[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
		return als::BusResult::Ok;
	}
	default:
		return als::BusResult::NoResponse;
	}
}

als::BusResult cmWrite(void *ctx, uint8_t addr, const uint8_t *data, uint16_t len) {
	auto *m = static_cast<CmMock *>(ctx);
	if (m->notReady)
		return als::BusResult::BusNotReady;
	if (addr != als::kCm32181Address || m->nack)
		return als::BusResult::NoResponse;
	if (m->writeResult != als::BusResult::Ok)
		return m->writeResult;
	if (!data || len != 3)
		return als::BusResult::TransferError;
	const uint8_t reg = data[0];
	if (reg > 3)
		return als::BusResult::NoResponse;
	const uint16_t v = static_cast<uint16_t>(data[1] | (static_cast<uint16_t>(data[2]) << 8));
	m->regs[reg] = v;
	m->writes++;
	m->writeLog.push_back({reg, v});
	return als::BusResult::Ok;
}

als::I2CBus makeCmBus(CmMock &m) {
	als::I2CBus bus;
	bus.ctx = &m;
	bus.writeRead = &cmRead;
	bus.write = &cmWrite;
	return bus;
}

// ---------------------------------------------------------------------------
// Mock STK3311 device
// ---------------------------------------------------------------------------

struct StkMock {
	uint8_t id {0x1D};
	uint8_t state {0x00};
	uint8_t alsCtrl {0x00};
	uint16_t als {0};
	bool nack {false};
	bool notReady {false};
	als::BusResult writeResult {als::BusResult::Ok};
	bool alsReadFails {false};
	bool failAlsCtrlRead {false};
	bool overrideStateReadbackAfterWrite {false};
	uint8_t stateReadbackOverride {0};
	int writes {0};
	std::vector<std::pair<uint8_t, uint8_t>> writeLog;
};

als::BusResult stkRead(void *ctx, uint8_t addr, const uint8_t *w, uint16_t wlen, uint8_t *r, uint16_t rlen) {
	auto *m = static_cast<StkMock *>(ctx);
	if (m->notReady)
		return als::BusResult::BusNotReady;
	if (addr != als::kStk3310Address || m->nack)
		return als::BusResult::NoResponse;
	if (!w || wlen < 1 || !r || rlen < 1)
		return als::BusResult::TransferError;
	const uint8_t reg = w[0];
	switch (reg) {
	case 0x3E:
		r[0] = m->id;
		return als::BusResult::Ok;
	case 0x00:
		if (m->overrideStateReadbackAfterWrite && m->writes > 0)
			r[0] = m->stateReadbackOverride;
		else
			r[0] = m->state;
		return als::BusResult::Ok;
	case 0x02:
		if (m->failAlsCtrlRead)
			return als::BusResult::NoResponse;
		r[0] = m->alsCtrl;
		return als::BusResult::Ok;
	case 0x13:
		if (m->alsReadFails)
			return als::BusResult::NoResponse;
		if (rlen < 2)
			return als::BusResult::TransferError;
		r[0] = static_cast<uint8_t>((m->als >> 8) & 0xFF);
		r[1] = static_cast<uint8_t>(m->als & 0xFF);
		return als::BusResult::Ok;
	default:
		return als::BusResult::NoResponse;
	}
}

als::BusResult stkWrite(void *ctx, uint8_t addr, const uint8_t *data, uint16_t len) {
	auto *m = static_cast<StkMock *>(ctx);
	if (m->notReady)
		return als::BusResult::BusNotReady;
	if (addr != als::kStk3310Address || m->nack)
		return als::BusResult::NoResponse;
	if (m->writeResult != als::BusResult::Ok)
		return m->writeResult;
	if (!data || len != 2)
		return als::BusResult::TransferError;
	if (data[0] == 0x00) {
		m->state = data[1];
		m->writes++;
		m->writeLog.push_back({data[0], data[1]});
		return als::BusResult::Ok;
	}
	return als::BusResult::NoResponse;
}

als::I2CBus makeStkBus(StkMock &m) {
	als::I2CBus bus;
	bus.ctx = &m;
	bus.writeRead = &stkRead;
	bus.write = &stkWrite;
	return bus;
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

void testCmIds() {
	const uint8_t good[] = {0x18, 0x81, 0x82, 0x83};
	for (uint8_t id : good) {
		CmMock m;
		m.idLo = id;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		CHECK_EQ_U32(d.getChipId(), id);
		CHECK_EQ_U32(m.writes, 0);
	}
	const uint8_t bad[] = {0x00, 0x17, 0x19, 0x80, 0x84, 0xFF};
	for (uint8_t id : bad) {
		CmMock m;
		m.idLo = id;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(!d.probe());
		CHECK(d.lastStatus == als::Status::IdMismatch || d.lastStatus == als::Status::NoResponse);
		CHECK_EQ_U32(m.writes, 0);
	}
	CmMock m;
	m.nack = true;
	als::CM32181 d;
	d.init(makeCmBus(m));
	CHECK(!d.probe());
	CHECK(d.lastStatus == als::Status::NoResponse);
	CHECK_EQ_U32(m.writes, 0);

	CmMock nr;
	nr.notReady = true;
	d.init(makeCmBus(nr));
	CHECK(!d.probe());
	CHECK(d.lastStatus == als::Status::BusNotReady);
	CHECK_EQ_U32(nr.writes, 0);
}

void testCmDefaultFlow() {
	CmMock m;
	m.als = 7500;
	als::CM32181 d;
	d.init(makeCmBus(m));
	CHECK(d.probe());
	CHECK(d.start());
	CHECK(d.isReady());
	CHECK_EQ_U32(d.getActiveCmd(), 0x0800);
	CHECK_EQ_U32(d.getActiveItUs(), 100000);
	CHECK_EQ_U32(d.getLuxPerBit(), 500);
	CHECK_EQ_U32(d.getCalibScale(), 100000);
	CHECK_EQ_U32(d.getBaseItUs(), 800000);
	CHECK_EQ_U32(m.regs[0], 0x0800);
	uint16_t raw = 0;
	uint32_t lux = 0;
	CHECK(d.read(raw, lux));
	CHECK_EQ_U32(raw, 7500);
	CHECK_EQ_U32(lux, 300);
	m.als = 0;
	CHECK(d.readLux(lux));
	CHECK_EQ_U32(lux, 0);
	m.als = 100;
	CHECK(d.readLux(lux));
	CHECK_EQ_U32(lux, 4);
	m.als = 65535;
	CHECK(d.readLux(lux));
	CHECK_EQ_U32(lux, 2621);
}

void testCmCpm() {
	// Case A: CPM0 sets CMD IT=400ms, CPM1 uses the default calibscale.
	{
		CmMock m;
		m.als = 5000;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		const uint64_t cpm0[7] = {0x7DB5, 0, 0x01, 0x0880, 0, 0, 0};
		CHECK(d.applyCPM0(cpm0, 7));
		const uint64_t cpm1[3] = {1000, 100000, 100000};
		CHECK(d.applyCPM1(cpm1, 3));
		CHECK(d.start());
		CHECK_EQ_U32(d.getActiveItUs(), 400000);
		CHECK_EQ_U32(d.getBaseItUs(), 800000);
		CHECK_EQ_U32(d.getLuxPerBit(), 1000);
		CHECK_EQ_U32(d.getCalibScale(), 100000);
		CHECK_EQ_U32(m.regs[0], 0x0880);
		uint32_t lux = 0;
		CHECK(d.readLux(lux));
		CHECK_EQ_U32(lux, 100);
	}
	// Case B: CPM0 bitmap sets reg0 and reg2, CPM1 calibscale != 100000 so
	// Linux re-bases lux_per_bit to the current IT (400 ms).
	{
		CmMock m;
		m.als = 8000;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		const uint64_t cpm0[7] = {0x7DB5, 0, 0x05, 0x0880, 0x0000, 0x1234, 0x0000};
		CHECK(d.applyCPM0(cpm0, 7));
		const uint64_t cpm1[3] = {1000, 125000, 100000};
		CHECK(d.applyCPM1(cpm1, 3));
		CHECK(d.start());
		CHECK_EQ_U32(d.getActiveItUs(), 400000);
		CHECK_EQ_U32(d.getBaseItUs(), 400000);
		CHECK_EQ_U32(d.getCalibScale(), 125000);
		CHECK_EQ_U32(m.regs[0], 0x0880);
		CHECK_EQ_U32(m.regs[2], 0x1234);
		CHECK_EQ_U32(m.writes, 2);
		bool sawReg2 = false;
		for (const auto &w : m.writeLog)
			if (w.first == 2 && w.second == 0x1234)
				sawReg2 = true;
		CHECK(sawReg2);
		uint32_t lux = 0;
		CHECK(d.readLux(lux));
		CHECK_EQ_U32(lux, 100);
	}
	// Case C: short CPM packages are ignored, defaults stay.
	{
		CmMock m;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		const uint64_t cpm0Short[3] = {0x7DB5, 0, 0xFF};
		CHECK(!d.applyCPM0(cpm0Short, 3));
		const uint64_t cpm1Short[2] = {1, 2};
		CHECK(!d.applyCPM1(cpm1Short, 2));
		CHECK_EQ_U32(d.getLuxPerBit(), 500);
		CHECK_EQ_U32(d.getCalibScale(), 100000);
	}
	// Case D: bitmap is masked to package count - 3 (n=2 -> 0x03).
	{
		CmMock m;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		const uint64_t cpm0[5] = {0x7DB5, 0, 0xFF, 0x08C0, 0x2222};
		CHECK(d.applyCPM0(cpm0, 5));
		CHECK_EQ_U32(d.getConfBitmap(), 0x03);
		CHECK(d.start());
		CHECK_EQ_U32(m.regs[0], 0x08C0);
		CHECK_EQ_U32(m.regs[1], 0x2222);
		CHECK_EQ_U32(m.writes, 2);
	}
	// Case E: invalid CMD/IT must be rejected before any write happens.
	{
		CmMock m;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		const uint64_t cpm0[7] = {0x7DB5, 0, 0x01, 0x0FC0, 0, 0, 0};
		CHECK(d.applyCPM0(cpm0, 7));
		CHECK(!d.start());
		CHECK(d.lastStatus == als::Status::InvalidConfig);
		CHECK_EQ_U32(m.writes, 0);
	}
}

void testCmErrors() {
	{
		CmMock m;
		m.writeResult = als::BusResult::NoResponse;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		CHECK(!d.start());
		CHECK(!d.isReady());
		CHECK(d.lastStatus == als::Status::NoResponse);
		uint32_t lux = 0;
		CHECK(!d.readLux(lux));
		CHECK(d.lastStatus == als::Status::InvalidConfig);
	}
	{
		CmMock m;
		m.writeResult = als::BusResult::BusNotReady;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		CHECK(!d.start());
		CHECK(d.lastStatus == als::Status::BusNotReady);
	}
	{
		CmMock m;
		m.overrideCmdReadback = true;
		m.cmdReadback = 0x0FC0; // invalid IT bits
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		CHECK(!d.start());
		CHECK(d.lastStatus == als::Status::InvalidConfig);
	}
	{
		CmMock m;
		m.als = 7500;
		als::CM32181 d;
		d.init(makeCmBus(m));
		CHECK(d.probe());
		CHECK(d.start());
		m.alsReadFails = true;
		uint32_t lux = 0;
		CHECK(!d.readLux(lux));
		CHECK(d.lastStatus == als::Status::NoResponse);
	}
}

void testStkIds() {
	const uint8_t good[] = {0x31, 0x13, 0x1D, 0x15, 0x1E, 0x12, 0x5E, 0x51, 0x5F, 0x95};
	for (uint8_t id : good) {
		StkMock m;
		m.id = id;
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(d.probe());
		CHECK_EQ_U32(d.getChipId(), id);
		CHECK_EQ_U32(m.writes, 0);
	}
	const uint8_t bad[] = {0x00, 0x12 + 0x30, 0x1C, 0x1F, 0x50, 0xFF};
	for (uint8_t id : bad) {
		if (als::stk3310IdSupported(id))
			continue;
		StkMock m;
		m.id = id;
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(!d.probe());
		CHECK(d.lastStatus == als::Status::IdMismatch);
		CHECK_EQ_U32(m.writes, 0);
	}
	StkMock m;
	m.nack = true;
	als::STK3310 d;
	d.init(makeStkBus(m));
	CHECK(!d.probe());
	CHECK(d.lastStatus == als::Status::NoResponse);
	CHECK_EQ_U32(m.writes, 0);
}

void testStkFlow() {
	{
		StkMock m;
		m.id = 0x1D;
		m.state = 0x08; // reserved bit set; must be preserved
		m.alsCtrl = 0x00;
		m.als = 100;
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(d.probe());
		CHECK(d.start());
		CHECK(d.isReady());
		CHECK_EQ_U32(m.writes, 1);
		CHECK_EQ_U32(m.state, 0x0B);
		CHECK_EQ_U32(d.getState(), 0x0B);
		CHECK_EQ_U32(d.getAlsCtrl(), 0x00);
		CHECK_EQ_U32(d.getGainIdx(), 0);
		CHECK_EQ_U32(d.getItIdx(), 0);
		uint16_t raw = 0;
		uint32_t lux = 0;
		CHECK(d.read(raw, lux));
		CHECK_EQ_U32(raw, 100);
		CHECK_EQ_U32(lux, 640);
		m.als = 0x1234;
		CHECK(d.read(raw, lux));
		CHECK_EQ_U32(raw, 0x1234);
		CHECK_EQ_U32(lux, als::stk3310Lux(0x1234, 0, 0));
	}
	// gain / integration-time combinations
	struct StkCase { uint8_t ctrl; uint8_t gain; uint8_t it; uint16_t raw; uint32_t expected; };
	const StkCase cases[] = {
		{0x10, 1, 0, 1000, 1600},
		{0x29, 2, 9, 24000, 18},
		{0x39, 3, 9, 65535, 12},
		{0x09, 0, 9, 24000, 300},
		{0x8D, 0, 13, 60000, 46},
	};
	for (const auto &c : cases) {
		StkMock m;
		m.alsCtrl = c.ctrl;
		m.als = c.raw;
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(d.probe());
		CHECK(d.start());
		CHECK_EQ_U32(d.getGainIdx(), c.gain);
		CHECK_EQ_U32(d.getItIdx(), c.it);
		uint32_t lux = 0;
		CHECK(d.readLux(lux));
		CHECK_EQ_U32(lux, c.expected);
	}
}

void testStkErrors() {
	{
		StkMock m;
		m.id = 0x77; // unknown
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(!d.probe());
		CHECK(d.lastStatus == als::Status::IdMismatch);
		CHECK_EQ_U32(m.writes, 0);
	}
	{
		StkMock m;
		m.notReady = true;
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(!d.probe());
		CHECK(d.lastStatus == als::Status::BusNotReady);
		CHECK_EQ_U32(m.writes, 0);
	}
	{
		StkMock m;
		m.writeResult = als::BusResult::NoResponse;
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(d.probe());
		CHECK(!d.start());
		CHECK(!d.isReady());
		CHECK(d.lastStatus == als::Status::NoResponse);
		uint32_t lux = 0;
		CHECK(!d.readLux(lux));
		CHECK(d.lastStatus == als::Status::InvalidConfig);
	}
	{
		StkMock m;
		m.overrideStateReadbackAfterWrite = true;
		m.stateReadbackOverride = 0x01;
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(d.probe());
		CHECK(!d.start());
		CHECK(d.lastStatus == als::Status::InvalidConfig);
	}
	{
		StkMock m;
		m.failAlsCtrlRead = true;
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(d.probe());
		CHECK(!d.start());
		CHECK(d.lastStatus == als::Status::NoResponse);
	}
	{
		StkMock m;
		m.als = 1000;
		als::STK3310 d;
		d.init(makeStkBus(m));
		CHECK(d.probe());
		CHECK(d.start());
		m.alsReadFails = true;
		uint32_t lux = 0;
		CHECK(!d.readLux(lux));
		CHECK(d.lastStatus == als::Status::NoResponse);
	}
}

void testSharedFixtures() {
	// CM fixture table
	std::vector<std::vector<std::string>> rows;
	if (loadCsv(fixtureDir() + "/cm_lux_fixtures.csv", rows)) {
		CHECK(!rows.empty());
		int n = 0;
		for (const auto &r : rows) {
			if (r.size() < 7) {
				CHECK(false);
				continue;
			}
			const unsigned chip = static_cast<unsigned>(parseNum(r[0]));
			const unsigned itUs = static_cast<unsigned>(parseNum(r[1]));
			const unsigned baseItUs = static_cast<unsigned>(parseNum(r[2]));
			const unsigned lpb = static_cast<unsigned>(parseNum(r[3]));
			const unsigned calib = static_cast<unsigned>(parseNum(r[4]));
			const unsigned raw = static_cast<unsigned>(parseNum(r[5]));
			const unsigned expected = static_cast<unsigned>(parseNum(r[6]));
			CHECK(chip == 0x18 || chip == 0x81 || chip == 0x82 || chip == 0x83);
			CHECK_EQ_U32(als::cm32181Lux(lpb, baseItUs, itUs, raw, calib), expected);
			n++;
		}
		CHECK(n >= 14);
	}
	// STK fixture table
	rows.clear();
	if (loadCsv(fixtureDir() + "/stk_lux_fixtures.csv", rows)) {
		CHECK(!rows.empty());
		int n = 0;
		for (const auto &r : rows) {
			if (r.size() < 4) {
				CHECK(false);
				continue;
			}
			const unsigned gain = static_cast<unsigned>(parseNum(r[0]));
			const unsigned itIdx = static_cast<unsigned>(parseNum(r[1]));
			const unsigned raw = static_cast<unsigned>(parseNum(r[2]));
			const unsigned expected = static_cast<unsigned>(parseNum(r[3]));
			CHECK(gain <= 3);
			CHECK(itIdx <= 15);
			CHECK_EQ_U32(als::stk3310Lux(static_cast<uint16_t>(raw), static_cast<uint8_t>(gain), static_cast<uint8_t>(itIdx)), expected);
			n++;
		}
		CHECK(n >= 15);
	}
}

void testSmcFormat() {
	// Observed ALV0 bytes for fixed 300 lux in mac_smc_als_read.txt:
	//   01 01 01 2c 00 00 00 4b 00 00
	// valid=1, highGain=1, chan0=0x012c big-endian, chan1=0, roomLux=300<<14 big-endian.
	const uint32_t lux = 300;
	CHECK_EQ_U32(als::smcRoomLux(lux), 0x004B0000);
	CHECK_EQ_U32(als::smcRoomLux(65535), 0x3FFFC000);
	CHECK_EQ_U32(als::smcRoomLux(0), 0);

	uint8_t bytes[10] = {0};
	bytes[0] = 1; // valid
	bytes[1] = 1; // highGain
	bytes[2] = static_cast<uint8_t>((lux >> 8) & 0xFF);
	bytes[3] = static_cast<uint8_t>(lux & 0xFF);
	bytes[4] = 0;
	bytes[5] = 0;
	const uint32_t room = als::smcRoomLux(lux);
	bytes[6] = static_cast<uint8_t>((room >> 24) & 0xFF);
	bytes[7] = static_cast<uint8_t>((room >> 16) & 0xFF);
	bytes[8] = static_cast<uint8_t>((room >> 8) & 0xFF);
	bytes[9] = static_cast<uint8_t>(room & 0xFF);
	const uint8_t expected[10] = {0x01, 0x01, 0x01, 0x2c, 0x00, 0x00, 0x00, 0x4b, 0x00, 0x00};
	CHECK(std::memcmp(bytes, expected, sizeof(bytes)) == 0);

	// Both driver paths must be able to produce the exact same 300 lux value.
	CHECK_EQ_U32(als::cm32181Lux(500, 800000, 100000, 7500, 100000), 300);
	CHECK_EQ_U32(als::stk3310Lux(24000, 0, 9), 300);
}

} // namespace

int main() {
	testCmIds();
	testCmDefaultFlow();
	testCmCpm();
	testCmErrors();
	testStkIds();
	testStkFlow();
	testStkErrors();
	testSharedFixtures();
	testSmcFormat();

	std::printf("als_regs_test: %d checks, %d failures\n", gChecks, gFails);
	return gFails == 0 ? 0 : 1;
}
