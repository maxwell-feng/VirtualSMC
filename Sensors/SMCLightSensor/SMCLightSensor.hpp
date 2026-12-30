//
//  SMCLightSensor.hpp
//  SMCLightSensor
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#ifndef SMCLightSensor_hpp
#define SMCLightSensor_hpp

#include <IOKit/IOService.h>
#include <VirtualSMCSDK/kern_vsmcapi.hpp>
#include <Headers/kern_util.hpp>

#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/IOTimerEventSource.h>

#include "AmbientLightValue.hpp"
#include "ALSRegs.hpp"

#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>

class EXPORT SMCLightSensor : public IOService {
	OSDeclareDefaultStructors(SMCLightSensor)

	/**
	 *  VirtualSMC service registration notifier
	 */
	IONotifier *vsmcNotifier {nullptr};

	/**
	 *  A workloop in charge of handling timer events with requests.
	 */
	IOWorkLoop *workloop {nullptr};

	/**
	 *  Workloop timer event source for status updates
	 */
	IOTimerEventSource *poller {nullptr};

	/**
	 *  Refresh sensor values to inform macOS with light changes
	 *
	 *  @param post  post an SMC notification
	 */
	bool refreshSensor(bool post);

	/**
	 *  Interrupt submission timeout
	 */
	static constexpr uint32_t SensorUpdateTimeoutMS {1000};

	/**
	 *  Key name definitions
	 */
	static constexpr SMC_KEY KeyAL   = SMC_MAKE_IDENTIFIER('A','L','!',' ');
	static constexpr SMC_KEY KeyALI0 = SMC_MAKE_IDENTIFIER('A','L','I','0');
	static constexpr SMC_KEY KeyALI1 = SMC_MAKE_IDENTIFIER('A','L','I','1');
	static constexpr SMC_KEY KeyALRV = SMC_MAKE_IDENTIFIER('A','L','R','V');
	static constexpr SMC_KEY KeyALV0 = SMC_MAKE_IDENTIFIER('A','L','V','0');
	static constexpr SMC_KEY KeyALV1 = SMC_MAKE_IDENTIFIER('A','L','V','1');
	static constexpr SMC_KEY KeyLKSB = SMC_MAKE_IDENTIFIER('L','K','S','B');
	static constexpr SMC_KEY KeyLKSS = SMC_MAKE_IDENTIFIER('L','K','S','S');
	static constexpr SMC_KEY KeyMSLD = SMC_MAKE_IDENTIFIER('M','S','L','D');

	/**
	 *  Registered plugin instance
	 */
	VirtualSMCAPI::Plugin vsmcPlugin {
		xStringify(PRODUCT_NAME),
		parseModuleVersion(xStringify(MODULE_VERSION)),
		VirtualSMCAPI::Version,
	};

	/**
	 *  ALSSensor structure contains sensor-specific information for this system
	 */
	struct ALSSensor {
		/**
		 *  Supported sensor types
		 */
		enum Type : uint8_t {
			NoSensor  = 0,
			BS520     = 1,
			TSL2561CS = 2,
			LX1973A   = 3,
			ISL29003  = 4,
			Unknown7  = 7
		};

		/**
		 *  Sensor type
		 */
		Type sensorType {Type::NoSensor};

		/**
		 * TRUE if no lid or if sensor works with closed lid.
		 * FALSE otherwise.
		 */
		bool validWhenLidClosed {false};

		/**
		 *  Possibly ID
		 */
		uint8_t unknown {0};

		/**
		 * TRUE if the SIL brightness depends on this sensor's value.
		 * FALSE otherwise.
		 */
		bool controlSIL {false};
	};

	/**
	 *  Keyboard backlight brightness
	 */
	struct lkb {
		uint8_t unknown0 {0};
		uint8_t unknown1 {1};
	};

	struct lks {
		uint8_t unknown0 {0};
		uint8_t unknown1 {1};
	};

	/**
	 *  Ambient light device
	 */
	IOACPIPlatformDevice *alsdDevice {nullptr};

	/**
	 *  Current lux value obtained from ACPI
	 */
	_Atomic(uint32_t) currentLux;

	/**
	 *  Supported ALS bits
	 */
	ALSForceBits forceBits;

	/**
	 *  Real I2C ALS backend state (Hi10 Max CPLM3218 / STK3311)
	 */
	enum class RealBackend : uint8_t {
		None = 0,
		CPLM3218,
		STK3311,
	};

	enum class InitResult : uint8_t {
		NotFound = 0,
		Retry,
		Failed,
		Success,
	};

	struct NubContext {
		IOService *nub {nullptr};
		IOACPIPlatformDevice *acpiDevice {nullptr};
		const OSSymbol *transferKey {nullptr};
		als::BusResult lastBusResult {als::BusResult::Ok};
		IOReturn lastIorReturn {kIOReturnSuccess};
	};

	/**
	 *  Number of 1-second init attempts before falling back to ACPI _ALI
	 */
	static constexpr uint32_t MaxRealInitAttempts {15};

	/**
	 *  Consecutive failed real sensor reads before marking the SMC value invalid
	 */
	static constexpr uint32_t MaxRealReadErrors {3};

	NubContext nubContext;
	als::CM32181 cplm3218;
	als::STK3310 stk3310;
	RealBackend realBackend {RealBackend::None};
	bool realSensorActive {false};
	bool realSensorResolved {false};
	bool cplmFailed {false};
	bool stkFailed {false};
	bool realErrorLogged {false};
	uint32_t realInitAttempts {0};
	uint32_t realReadErrors {0};
	uint32_t diagRaw {0xFFFFFFFF};
	uint32_t diagLux {0xFFFFFFFF};

	void tryInitRealSensor();
	InitResult initCplm3218();
	InitResult initStk3311();
	bool readRealSensor(uint16_t &raw, uint32_t &lux);
	void releaseNubContext();
	IOService *findAlsNub(const char *deviceName, const char *hidName, uint8_t address);
	static bool osObjectEqualsString(const OSObject *obj, const char *str);
	static bool osDataContainsString(const OSData *data, const char *token);
	static bool extractAcpiInts(IOACPIPlatformDevice *dev, const char *name, uint64_t *values, int maxCount, int &count);
	static als::BusResult nubWriteRead(void *ctx, uint8_t addr, const uint8_t *writeBuf, uint16_t writeLen, uint8_t *readBuf, uint16_t readLen);
	static als::BusResult nubWrite(void *ctx, uint8_t addr, const uint8_t *data, uint16_t length);
	static als::BusResult transferOnNub(NubContext *ctx, uint8_t addr, const uint8_t *writeBuf, uint16_t writeLen, uint8_t *readBuf, uint16_t readLen);

public:

	/**
	 *  Class contstruction method
	 *
	 *  @param dict registry entry table
	 *
	 *  @return true on success
	 */
	bool init(OSDictionary *dict) override;

	/**
	 *  Decide on whether to load or not by checking the processor compatibility.
	 *
	 *  @param provider  parent IOService object
	 *  @param score     probing score
	 *
	 *  @return self if we could load anyhow
	 */
	IOService *probe(IOService *provider, SInt32 *score) override;
	
	/**
	 *  Add VirtualSMC listening notification.
	 *
	 *  @param provider  parent IOService object
	 *
	 *  @return true on success
	 */
	bool start(IOService *provider) override;
	
	/**
	 *  Detect unloads, though they are prohibited.
	 *
	 *  @param provider  parent IOService object
	 */
	void stop(IOService *provider) override;
	
	/**
	 *  Submit the keys to received VirtualSMC service.
	 *
	 *  @param sensors   SMCLightSensor service
	 *  @param refCon    reference
	 *  @param vsmc      VirtualSMC service
	 *  @param notifier  created notifier
	 */
	static bool vsmcNotificationHandler(void *sensors, void *refCon, IOService *vsmc, IONotifier *notifier);
};

#endif /* SMCLightSensor_hpp */
