/* Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Loaded into Android's /system/bin/sensorservice in a takeover. That program
 * is the sensor service by itself, which else runs inside system_server, and it
 * waits for ever for services that only system_server has. Here are the calls
 * it would wait in, each with the answer "nobody restricts anything".
 *
 * They are looked up before Android's own because this file is preloaded, and
 * only in that process: a stand-in service, as in StandIn.java, would answer
 * the camera's and the sound's services too, and theirs are right to wait.
 * The names are the same from Android 10 to 17. C++, because a class that is
 * returned goes another way than C's structs. */
#include <android/api-level.h>
#include <dlfcn.h>
#include <string.h>

#define CALL(name, symbol, answer)                                             \
  extern "C" int name(void) __asm__(symbol);                                   \
  int name(void) { return answer; }

CALL(watch_uids,
     "_ZN7android15ActivityManager19registerUidObserverERKNS_2spINS_"
     "12IUidObserverEEEiiRKNS_8String16E",
     0)
CALL(watch_privacy,
     "_ZN7android20SensorPrivacyManager24addSensorPrivacyListenerERKNS_"
     "2spINS_8hardware22ISensorPrivacyListenerEEE",
     0)
CALL(privacy, "_ZN7android20SensorPrivacyManager22isSensorPrivacyEnabledEv", 0)
/* Android 12's name for the microphone's switch, and that of 13 and later. */
CALL(watch_microphone_12,
     "_ZN7android20SensorPrivacyManager34addIndividualSensorPrivacyListenerE"
     "iiRKNS_2spINS_8hardware22ISensorPrivacyListenerEEE",
     0)
CALL(microphone_12,
     "_ZN7android20SensorPrivacyManager32isIndividualSensorPrivacyEnabledEii", 0)
CALL(watch_microphone,
     "_ZN7android20SensorPrivacyManager30addToggleSensorPrivacyListenerERKNS_"
     "2spINS_8hardware22ISensorPrivacyListenerEEE",
     0)
CALL(microphone,
     "_ZN7android20SensorPrivacyManager28isToggleSensorPrivacyEnabledEii", 0)
/* No app op: for a step counter it would wait 10 seconds. */
CALL(app_op, "_ZN7android13AppOpsManager18permissionToOpCodeERKNS_8String16E",
     -1)

/* An android::sp<IServiceManager>, as far as returning one goes. */
struct pointer {
  void *to;
  ~pointer() {}
};
extern "C" pointer services(void)
    __asm__("_ZN7android21defaultServiceManagerEv");

/* From Android 13 on the service first asks "package_native" whether this is a
 * car, and takes no service manager at all for a no. */
pointer services(void) {
  static pointer (*const real)(void) = reinterpret_cast<pointer (*)(void)>(
      dlsym(RTLD_NEXT, "_ZN7android21defaultServiceManagerEv"));
  static bool asks = android_get_device_api_level() >= 33;
  Dl_info from;
  if (asks && dladdr(__builtin_return_address(0), &from) &&
      strstr(from.dli_fname, "/libsensorservice.so")) {
    asks = false;
    return {nullptr};
  }
  return real();
}
