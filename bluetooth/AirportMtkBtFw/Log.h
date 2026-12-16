//
//  Log.h
//  AirportMtkBtFw
//
//  Created by laobamac on 2026/5/30.
//  Copyright © 2026 Aswini Soni (@Arxusion). All rights reserved.
//

#ifndef Log_h
#define Log_h

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>

class IOUSBHostDevice;

/*
 * Persistent bring-up log.
 *
 * IOLog only lands in the kernel printf buffer, which rotates away within
 * minutes on a busy system, so a failed Bluetooth bring-up is impossible to
 * inspect after the fact. This mirrors every line into a fixed ring buffer and
 * publishes it as the IORegistry property "MtkBtFwLog" on the USB device, so
 * one boot yields the entire sequence via:
 *
 *     ioreg -w0 -r -c IOUSBHostDevice -l | grep -o '"MtkBtFwLog[^;]*'
 *
 * Bind the device once it is known (probe/start); bind NULL on teardown so a
 * terminated device is never touched.
 */
void btFwLogBind(IOUSBHostDevice *dev);
void btFwLogAppend(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#define XYLog(fmt, x...) btFwLogAppend(fmt, ##x)

#endif /* Log_h */
