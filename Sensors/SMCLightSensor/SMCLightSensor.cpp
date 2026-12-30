//
//  SMCLightSensor.cpp
//  SMCLightSensor
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#include "SMCLightSensor.hpp"
#include <Headers/kern_version.hpp>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>

OSDefineMetaClassAndStructors(SMCLightSensor, IOService)

bool ADDPR(debugEnabled) = true;
uint32_t ADDPR(debugPrintDelay) = 0;

bool SMCLightSensor::init(OSDictionary *dict) {
	if (!IOService::init(dict)) {
		SYSLOG("alsd", "failed to init the parent");
		return false;
	}

	atomic_init(&currentLux, 0);
	return true;
}

IOService *SMCLightSensor::probe(IOService *provider, SInt32 *score) {
	DBGLOG("alsd", "probe");

	if (!IOService::probe(provider, score))	{
		SYSLOG("alsd", "failed to probe the parent");
		return nullptr;
	}

	auto dict = IOService::nameMatching("AppleACPIPlatformExpert");
	if (!dict) {
		SYSLOG("alsd", "WTF? Failed to create matching dictionary");
		return nullptr;
	}
	
	auto acpi = IOService::waitForMatchingService(dict);
	dict->release();
	
	if (!acpi) {
		SYSLOG("alsd", "WTF? No ACPI");
		return nullptr;
	}
	
	acpi->release();
	
	dict = IOService::nameMatching("ACPI0008");
	if (!dict) {
		SYSLOG("alsd", "WTF? Failed to create matching dictionary");
		return nullptr;
	}
	
	auto deviceIterator = IOService::getMatchingServices(dict);
	dict->release();
	
	if (!deviceIterator) {
		SYSLOG("alsd", "No iterator");
		return nullptr;
	}

	alsdDevice = OSDynamicCast(IOACPIPlatformDevice, deviceIterator->getNextObject());
	deviceIterator->release();
	
	if (!alsdDevice) {
		SYSLOG("alsd", "ACPI0008 device not found");
		return nullptr;
	}

	if (alsdDevice->validateObject("_ALI") != kIOReturnSuccess || !refreshSensor(false)) {
		SYSLOG("alsd", "No functional _ALI method on ALSD device");
		return nullptr;
	}

	ALSSensor sensor {ALSSensor::Type::Unknown7, true, 6, false};
	ALSSensor noSensor {ALSSensor::Type::NoSensor, false, 0, false};
	SMCAmbientLightValue::Value emptyValue;
	lkb lkb;
	lks lks;

	VirtualSMCAPI::addKey(KeyAL, vsmcPlugin.data, VirtualSMCAPI::valueWithUint16(0, &forceBits, SMC_KEY_ATTRIBUTE_READ | SMC_KEY_ATTRIBUTE_WRITE));
	VirtualSMCAPI::addKey(KeyALI0, vsmcPlugin.data, VirtualSMCAPI::valueWithData(
		reinterpret_cast<const SMC_DATA *>(&sensor), sizeof(sensor), SmcKeyTypeAli, nullptr, SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ));
	VirtualSMCAPI::addKey(KeyALI1, vsmcPlugin.data, VirtualSMCAPI::valueWithData(
		reinterpret_cast<const SMC_DATA *>(&noSensor), sizeof(noSensor), SmcKeyTypeAli, nullptr, SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ));
	VirtualSMCAPI::addKey(KeyALRV, vsmcPlugin.data, VirtualSMCAPI::valueWithUint16(1, nullptr, SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ));
	VirtualSMCAPI::addKey(KeyALV0, vsmcPlugin.data, VirtualSMCAPI::valueWithData(
		reinterpret_cast<const SMC_DATA *>(&emptyValue), sizeof(emptyValue), SmcKeyTypeAlv, new SMCAmbientLightValue(&currentLux, &forceBits),
		SMC_KEY_ATTRIBUTE_READ | SMC_KEY_ATTRIBUTE_WRITE));
	VirtualSMCAPI::addKey(KeyALV1, vsmcPlugin.data, VirtualSMCAPI::valueWithData(
		reinterpret_cast<const SMC_DATA *>(&emptyValue), sizeof(emptyValue), SmcKeyTypeAlv, nullptr,
		SMC_KEY_ATTRIBUTE_READ | SMC_KEY_ATTRIBUTE_WRITE));
	VirtualSMCAPI::addKey(KeyLKSB, vsmcPlugin.data, VirtualSMCAPI::valueWithData(reinterpret_cast<const SMC_DATA *>(&lkb), sizeof(lkb),
		SmcKeyTypeLkb, nullptr, SMC_KEY_ATTRIBUTE_READ | SMC_KEY_ATTRIBUTE_WRITE));
	VirtualSMCAPI::addKey(KeyLKSS, vsmcPlugin.data, VirtualSMCAPI::valueWithData(reinterpret_cast<const SMC_DATA *>(&lks), sizeof(lks),
		SmcKeyTypeLks, nullptr, SMC_KEY_ATTRIBUTE_READ | SMC_KEY_ATTRIBUTE_WRITE));
	VirtualSMCAPI::addKey(KeyMSLD, vsmcPlugin.data, VirtualSMCAPI::valueWithUint8(0));

	return this;
}

bool SMCLightSensor::start(IOService *provider) {
	DBGLOG("alsd", "start");
	
	if (!IOService::start(provider)) {
		SYSLOG("asld", "failed to start the parent");
		return false;
	}

	setProperty("VersionInfo", kextVersion);

	vsmcNotifier = VirtualSMCAPI::registerHandler(vsmcNotificationHandler, this);
	return vsmcNotifier != nullptr;
}

bool SMCLightSensor::vsmcNotificationHandler(void *sensors, void *refCon, IOService *vsmc, IONotifier *notifier) {
	if (sensors && vsmc) {
		DBGLOG("asld", "got vsmc notification");
		auto self = static_cast<SMCLightSensor *>(sensors);
		auto ret = vsmc->callPlatformFunction(VirtualSMCAPI::SubmitPlugin, true, sensors, &self->vsmcPlugin, nullptr, nullptr);
		if (ret == kIOReturnSuccess) {
			DBGLOG("asld", "submitted plugin");

			self->workloop = self->getWorkLoop();
			self->poller = IOTimerEventSource::timerEventSource(self, [](OSObject *object, IOTimerEventSource *sender) {
				auto ls = OSDynamicCast(SMCLightSensor, object);
				if (ls) ls->refreshSensor(true);
			});

			if (!self->poller || !self->workloop) {
				SYSLOG("asld", "failed to create poller or workloop");
				return false;
			}

			if (self->workloop->addEventSource(self->poller) != kIOReturnSuccess) {
				SYSLOG("asld", "failed to add timer event source to workloop");
				return false;
			}

			if (self->poller->setTimeoutMS(SensorUpdateTimeoutMS) != kIOReturnSuccess) {
				SYSLOG("asld", "failed to set timeout");
				return false;
			}

			return true;
		} else if (ret != kIOReturnUnsupported) {
			SYSLOG("asld", "plugin submission failure %X", ret);
		} else {
			DBGLOG("asld", "plugin submission to non vsmc");
		}
	} else {
		SYSLOG("asld", "got null vsmc notification");
	}

	return false;
}

bool SMCLightSensor::refreshSensor(bool post) {
	if (post && !realSensorActive && !realSensorResolved)
		tryInitRealSensor();

	bool haveReading = false;
	if (realSensorActive) {
		uint16_t raw = 0;
		uint32_t lux = 0;
		if (readRealSensor(raw, lux)) {
			atomic_store_explicit(&currentLux, lux, memory_order_release);
			haveReading = true;
		} else if (realReadErrors < MaxRealReadErrors) {
			// Keep the previous valid value across transient read failures.
			haveReading = true;
		} else {
			atomic_store_explicit(&currentLux, 0xFFFFFFFF, memory_order_release);
			haveReading = false;
		}
	} else {
		uint32_t lux = 0;
		auto ret = alsdDevice->evaluateInteger("_ALI", &lux);
		if (ret != kIOReturnSuccess)
			lux = 0xFFFFFFFF; // ACPI invalid

		atomic_store_explicit(&currentLux, lux, memory_order_release);
		haveReading = (ret == kIOReturnSuccess);
	}

	if (post) {
		VirtualSMCAPI::postInterrupt(SmcEventALSChange);
		poller->setTimeoutMS(SensorUpdateTimeoutMS);
	}

	return haveReading;
}

static inline bool alsStringEqual(const char *a, const char *b) {
	if (!a || !b)
		return false;
	while (*a && *b) {
		if (*a != *b)
			return false;
		a++;
		b++;
	}
	return *a == *b;
}

bool SMCLightSensor::osObjectEqualsString(const OSObject *obj, const char *str) {
	if (!obj || !str)
		return false;
	auto data = OSDynamicCast(OSData, obj);
	if (!data)
		return false;
	unsigned int len = data->getLength();
	auto bytes = static_cast<const char *>(data->getBytesNoCopy());
	if (!bytes)
		return false;
	while (len > 0 && bytes[len - 1] == '\0')
		len--;
	unsigned int slen = 0;
	while (str[slen])
		slen++;
	if (len != slen)
		return false;
	for (unsigned int i = 0; i < slen; i++) {
		if (bytes[i] != str[i])
			return false;
	}
	return true;
}

bool SMCLightSensor::osDataContainsString(const OSData *data, const char *token) {
	if (!data || !token)
		return false;
	auto bytes = static_cast<const char *>(data->getBytesNoCopy());
	unsigned int len = data->getLength();
	if (!bytes || !len)
		return false;
	unsigned int tlen = 0;
	while (token[tlen])
		tlen++;
	if (!tlen || tlen > len)
		return false;
	for (unsigned int i = 0; i + tlen <= len; i++) {
		unsigned int j = 0;
		while (j < tlen && bytes[i + j] == token[j])
			j++;
		if (j == tlen)
			return true;
	}
	return false;
}

IOService *SMCLightSensor::findAlsNub(const char *deviceName, const char *hidName, uint8_t address) {
	OSDictionary *match = IOService::serviceMatching("VoodooI2CDeviceNub");
	if (!match)
		return nullptr;
	OSIterator *iter = IOService::getMatchingServices(match);
	match->release();
	if (!iter)
		return nullptr;

	IOService *found = nullptr;
	IOService *service = nullptr;
	while ((service = OSDynamicCast(IOService, iter->getNextObject()))) {
		auto addrNum = OSDynamicCast(OSNumber, service->getProperty("i2cAddress"));
		if (!addrNum || addrNum->unsigned16BitValue() != address)
			continue;

		bool nameMatch = false;
		auto acpiObj = OSDynamicCast(IOService, service->getProperty("acpi-device"));
		if (acpiObj) {
			const char *regName = acpiObj->getName();
			if (regName && alsStringEqual(regName, deviceName))
				nameMatch = true;
			if (!nameMatch && osObjectEqualsString(acpiObj->getProperty("name"), hidName))
				nameMatch = true;
		}
		if (!nameMatch) {
			auto dp = OSDynamicCast(OSDictionary, service->getProperty("device-properties"));
			auto path = dp ? OSDynamicCast(OSData, dp->getObject("acpi-path")) : nullptr;
			if (path) {
				char token[32];
				unsigned int n = 0;
				token[n++] = '/';
				for (unsigned int i = 0; deviceName[i] && n + 2 < sizeof(token); i++)
					token[n++] = deviceName[i];
				token[n++] = '@';
				token[n] = '\0';
				nameMatch = osDataContainsString(path, token);
			}
		}
		if (!nameMatch)
			continue;

		found = service;
		found->retain();
		break;
	}
	iter->release();
	return found;
}

bool SMCLightSensor::extractAcpiInts(IOACPIPlatformDevice *dev, const char *name, uint64_t *values, int maxCount, int &count) {
	count = 0;
	if (!dev || !name || !values || maxCount <= 0)
		return false;
	OSObject *result = nullptr;
	if (dev->evaluateObject(name, &result) != kIOReturnSuccess || !result)
		return false;
	bool ok = false;
	OSArray *array = OSDynamicCast(OSArray, result);
	if (array) {
		int n = array->getCount();
		if (n > maxCount)
			n = maxCount;
		ok = n > 0;
		for (int i = 0; i < n; i++) {
			OSNumber *num = OSDynamicCast(OSNumber, array->getObject(i));
			if (!num) {
				ok = false;
				break;
			}
			values[i] = num->unsigned64BitValue();
			count = i + 1;
		}
		if (!ok)
			count = 0;
	} else {
		OSNumber *num = OSDynamicCast(OSNumber, result);
		if (num) {
			values[0] = num->unsigned64BitValue();
			count = 1;
			ok = true;
		}
	}
	result->release();
	return ok;
}

als::BusResult SMCLightSensor::transferOnNub(NubContext *ctx, uint8_t addr, const uint8_t *writeBuf, uint16_t writeLen, uint8_t *readBuf, uint16_t readLen) {
	if (!ctx || !ctx->nub || !ctx->transferKey) {
		if (ctx)
			ctx->lastBusResult = als::BusResult::BusNotReady;
		return als::BusResult::BusNotReady;
	}
	// Layout must match VoodooI2CTransferRequest from the VoodooI2C fork.
	struct TransferRequest {
		const UInt8 *write_buffer;
		UInt8 *read_buffer;
		UInt16 write_length;
		UInt16 read_length;
		UInt16 address;
		UInt16 flags;
	} req {writeBuf, readBuf, writeLen, readLen, addr, 0};

	IOReturn ret = ctx->nub->callPlatformFunction(ctx->transferKey, true, &req, nullptr, nullptr, nullptr);
	ctx->lastIorReturn = ret;
	als::BusResult br;
	if (ret == kIOReturnSuccess)
		br = als::BusResult::Ok;
	else if (ret == kIOReturnNotReady || ret == kIOReturnUnsupported || ret == kIOReturnNotPermitted ||
	         ret == kIOReturnBusy || ret == kIOReturnTimeout || ret == kIOReturnNotFound)
		br = als::BusResult::BusNotReady;
	else
		br = als::BusResult::NoResponse;
	ctx->lastBusResult = br;
	return br;
}

als::BusResult SMCLightSensor::nubWriteRead(void *ctx, uint8_t addr, const uint8_t *writeBuf, uint16_t writeLen, uint8_t *readBuf, uint16_t readLen) {
	return transferOnNub(static_cast<NubContext *>(ctx), addr, writeBuf, writeLen, readBuf, readLen);
}

als::BusResult SMCLightSensor::nubWrite(void *ctx, uint8_t addr, const uint8_t *data, uint16_t length) {
	return transferOnNub(static_cast<NubContext *>(ctx), addr, data, length, nullptr, 0);
}

void SMCLightSensor::releaseNubContext() {
	if (nubContext.nub) {
		nubContext.nub->release();
		nubContext.nub = nullptr;
	}
	if (nubContext.acpiDevice) {
		nubContext.acpiDevice->release();
		nubContext.acpiDevice = nullptr;
	}
	if (nubContext.transferKey) {
		nubContext.transferKey->release();
		nubContext.transferKey = nullptr;
	}
	nubContext.lastBusResult = als::BusResult::Ok;
	nubContext.lastIorReturn = kIOReturnSuccess;
}

SMCLightSensor::InitResult SMCLightSensor::initCplm3218() {
	IOService *nub = findAlsNub("ALSC", "CPLM3218", als::kCm32181Address);
	if (!nub)
		return InitResult::NotFound;
	nubContext.nub = nub; // retained by findAlsNub
	nubContext.acpiDevice = OSDynamicCast(IOACPIPlatformDevice, nub->getProperty("acpi-device"));
	if (nubContext.acpiDevice)
		nubContext.acpiDevice->retain();
	nubContext.transferKey = OSSymbol::withCString("VoodooI2CTransfer");
	if (!nubContext.transferKey) {
		releaseNubContext();
		return InitResult::Retry;
	}

	als::I2CBus bus;
	bus.ctx = &nubContext;
	bus.writeRead = &SMCLightSensor::nubWriteRead;
	bus.write = &SMCLightSensor::nubWrite;
	cplm3218.init(bus, als::kCm32181Address);
	if (!cplm3218.probe()) {
		als::Status st = cplm3218.lastStatus;
		DBGLOG("alsd", "CPLM3218 probe failed: %s (last ioret 0x%x)", als::statusName(st), nubContext.lastIorReturn);
		if (st == als::Status::BusNotReady) {
			setProperty("ALSProbeStatus", "bus-not-ready");
			releaseNubContext();
			return InitResult::Retry;
		}
		setProperty("ALSProbeStatus", als::statusName(st));
		releaseNubContext();
		return InitResult::Failed;
	}

	uint64_t vals[10];
	int count = 0;
	if (nubContext.acpiDevice && extractAcpiInts(nubContext.acpiDevice, "CPM0", vals, 10, count)) {
		bool applied = cplm3218.applyCPM0(vals, count);
		DBGLOG("alsd", "CPLM3218 CPM0 count=%d applied=%d", count, applied);
	} else {
		DBGLOG("alsd", "CPLM3218 CPM0 unavailable; using Linux defaults");
	}
	count = 0;
	if (nubContext.acpiDevice && extractAcpiInts(nubContext.acpiDevice, "CPM1", vals, 10, count)) {
		bool applied = cplm3218.applyCPM1(vals, count);
		DBGLOG("alsd", "CPLM3218 CPM1 count=%d applied=%d lux_per_bit=%u calib=%u", count, applied,
		       cplm3218.getLuxPerBit(), cplm3218.getCalibScale());
	} else {
		DBGLOG("alsd", "CPLM3218 CPM1 unavailable; using Linux defaults");
	}

	if (!cplm3218.start()) {
		als::Status st = cplm3218.lastStatus;
		SYSLOG("alsd", "CPLM3218 start failed: %s (last ioret 0x%x)", als::statusName(st), nubContext.lastIorReturn);
		if (st == als::Status::BusNotReady) {
			setProperty("ALSProbeStatus", "bus-not-ready");
			releaseNubContext();
			return InitResult::Retry;
		}
		setProperty("ALSProbeStatus", als::statusName(st));
		releaseNubContext();
		return InitResult::Failed;
	}

	realBackend = RealBackend::CPLM3218;
	realSensorActive = true;
	realSensorResolved = true;
	realReadErrors = 0;
	realErrorLogged = false;
	SYSLOG("alsd", "real ALS active: %s id=0x%02x CMD=0x%04x IT=%uus lux_per_bit=%u calib=%u base_it=%uus",
	       als::cm3218IdName(cplm3218.getChipId()), cplm3218.getChipId(), cplm3218.getActiveCmd(),
	       cplm3218.getActiveItUs(), cplm3218.getLuxPerBit(), cplm3218.getCalibScale(), cplm3218.getBaseItUs());
	setProperty("ALSBackend", "CPLM3218");
	setProperty("ALSProbeStatus", "ok");
	setProperty("ALSDeviceName", "ALSC");
	setProperty("ALSI2CAddress", (unsigned long long)als::kCm32181Address, 16);
	setProperty("ALSHardwareID", (unsigned long long)cplm3218.getChipId(), 8);
	setProperty("ALSChipName", als::cm3218IdName(cplm3218.getChipId()));
	setProperty("ALSCmd", (unsigned long long)cplm3218.getActiveCmd(), 16);
	setProperty("ALSIntegrationTimeUs", (unsigned long long)cplm3218.getActiveItUs(), 32);
	setProperty("ALSLuxPerBit", (unsigned long long)cplm3218.getLuxPerBit(), 32);
	setProperty("ALSCalibScale", (unsigned long long)cplm3218.getCalibScale(), 32);
	return InitResult::Success;
}

SMCLightSensor::InitResult SMCLightSensor::initStk3311() {
	IOService *nub = findAlsNub("ALSS", "STK3311", als::kStk3310Address);
	if (!nub)
		return InitResult::NotFound;
	nubContext.nub = nub; // retained by findAlsNub
	nubContext.acpiDevice = OSDynamicCast(IOACPIPlatformDevice, nub->getProperty("acpi-device"));
	if (nubContext.acpiDevice)
		nubContext.acpiDevice->retain();
	nubContext.transferKey = OSSymbol::withCString("VoodooI2CTransfer");
	if (!nubContext.transferKey) {
		releaseNubContext();
		return InitResult::Retry;
	}

	als::I2CBus bus;
	bus.ctx = &nubContext;
	bus.writeRead = &SMCLightSensor::nubWriteRead;
	bus.write = &SMCLightSensor::nubWrite;
	stk3310.init(bus, als::kStk3310Address);
	if (!stk3310.probe()) {
		als::Status st = stk3310.lastStatus;
		DBGLOG("alsd", "STK3311 probe failed: %s (last ioret 0x%x)", als::statusName(st), nubContext.lastIorReturn);
		if (st == als::Status::BusNotReady) {
			setProperty("ALSProbeStatus", "bus-not-ready");
			releaseNubContext();
			return InitResult::Retry;
		}
		setProperty("ALSProbeStatus", als::statusName(st));
		releaseNubContext();
		return InitResult::Failed;
	}

	if (!stk3310.start()) {
		als::Status st = stk3310.lastStatus;
		SYSLOG("alsd", "STK3311 start failed: %s (last ioret 0x%x)", als::statusName(st), nubContext.lastIorReturn);
		if (st == als::Status::BusNotReady) {
			setProperty("ALSProbeStatus", "bus-not-ready");
			releaseNubContext();
			return InitResult::Retry;
		}
		setProperty("ALSProbeStatus", als::statusName(st));
		releaseNubContext();
		return InitResult::Failed;
	}

	realBackend = RealBackend::STK3311;
	realSensorActive = true;
	realSensorResolved = true;
	realReadErrors = 0;
	realErrorLogged = false;
	SYSLOG("alsd", "real ALS active: %s id=0x%02x STATE=0x%02x ALSCTRL=0x%02x gain_idx=%u it_idx=%u",
	       als::stk3310IdName(stk3310.getChipId()), stk3310.getChipId(), stk3310.getState(),
	       stk3310.getAlsCtrl(), stk3310.getGainIdx(), stk3310.getItIdx());
	setProperty("ALSBackend", "STK3311");
	setProperty("ALSProbeStatus", "ok");
	setProperty("ALSDeviceName", "ALSS");
	setProperty("ALSI2CAddress", (unsigned long long)als::kStk3310Address, 16);
	setProperty("ALSHardwareID", (unsigned long long)stk3310.getChipId(), 8);
	setProperty("ALSChipName", als::stk3310IdName(stk3310.getChipId()));
	setProperty("ALSState", (unsigned long long)stk3310.getState(), 8);
	setProperty("ALSAlsCtrl", (unsigned long long)stk3310.getAlsCtrl(), 8);
	setProperty("ALSGainIdx", (unsigned long long)stk3310.getGainIdx(), 8);
	setProperty("ALSIntegrationTimeUs", (unsigned long long)als::kStkItUs[stk3310.getItIdx() & 0x0F], 32);
	return InitResult::Success;
}

void SMCLightSensor::tryInitRealSensor() {
	if (realSensorActive || realSensorResolved)
		return;

	if (checkKernelArgument("-alsnoi2c")) {
		realSensorResolved = true;
		setProperty("ALSBackend", "ACPI0008-fallback");
		setProperty("ALSProbeStatus", "disabled-by-bootarg");
		SYSLOG("alsd", "real ALS disabled by -alsnoi2c; using ACPI _ALI");
		return;
	}

	if (realInitAttempts >= MaxRealInitAttempts) {
		realSensorResolved = true;
		setProperty("ALSBackend", "ACPI0008-fallback");
		if (!getProperty("ALSProbeStatus"))
			setProperty("ALSProbeStatus", "not-found");
		SYSLOG("alsd", "real ALS unavailable after %u attempts; using ACPI _ALI", realInitAttempts);
		return;
	}

	realInitAttempts++;
	if (!cplmFailed) {
		InitResult r = initCplm3218();
		if (r == InitResult::Success)
			return;
		if (r == InitResult::Failed)
			cplmFailed = true;
	}
	if (!stkFailed && !realSensorActive) {
		InitResult r = initStk3311();
		if (r == InitResult::Success)
			return;
		if (r == InitResult::Failed)
			stkFailed = true;
	}

	if (cplmFailed && stkFailed) {
		realSensorResolved = true;
		setProperty("ALSBackend", "ACPI0008-fallback");
		SYSLOG("alsd", "both ALS candidates failed; using ACPI _ALI");
	}
}

bool SMCLightSensor::readRealSensor(uint16_t &raw, uint32_t &lux) {
	bool ok = false;
	if (realBackend == RealBackend::CPLM3218)
		ok = cplm3218.read(raw, lux);
	else if (realBackend == RealBackend::STK3311)
		ok = stk3310.read(raw, lux);
	if (!ok) {
		realReadErrors++;
		if (!realErrorLogged && realReadErrors >= MaxRealReadErrors) {
			realErrorLogged = true;
			const char *st = realBackend == RealBackend::CPLM3218 ?
				als::statusName(cplm3218.lastStatus) : als::statusName(stk3310.lastStatus);
			SYSLOG("alsd", "real ALS read failed %u times (%s); marking SMC value invalid", realReadErrors, st);
			setProperty("ALSReadStatus", "read-failed");
		}
		return false;
	}
	realReadErrors = 0;
	if (realErrorLogged) {
		realErrorLogged = false;
		setProperty("ALSReadStatus", "ok");
	}
	if (raw != diagRaw || lux != diagLux) {
		diagRaw = raw;
		diagLux = lux;
		setProperty("ALSLastRaw", (unsigned long long)raw, 16);
		setProperty("ALSLastLux", (unsigned long long)lux, 32);
	}
	return true;
}

void SMCLightSensor::stop(IOService *provider) {
	PANIC("alsd", "called stop!!!");

	// In case this is supported one day
#if 0
	if (poller)
		poller->cancelTimeout();
	if (workloop && poller)
		workloop->removeEventSource(poller);
	OSSafeReleaseNULL(workloop);
	OSSafeReleaseNULL(poller);
#endif
}

EXPORT extern "C" kern_return_t ADDPR(kern_start)(kmod_info_t *, void *) {
	// Report success but actually do not start and let I/O Kit unload us.
	// This works better and increases boot speed in some cases.
	lilu_get_boot_args("liludelay", &ADDPR(debugPrintDelay), sizeof(ADDPR(debugPrintDelay)));
	ADDPR(debugEnabled) = checkKernelArgument("-vsmcdbg") || checkKernelArgument("-alsddbg") || checkKernelArgument("-liludbgall");
	return KERN_SUCCESS;
}

EXPORT extern "C" kern_return_t ADDPR(kern_stop)(kmod_info_t *, void *) {
	// It is not safe to unload VirtualSMC plugins!
	return KERN_FAILURE;
}
