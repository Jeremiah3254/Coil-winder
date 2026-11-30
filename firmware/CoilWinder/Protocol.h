// Protocol.h — USB serial, one JSON object per line (same format the desktop app in /app speaks).
#pragma once
class Machine;
namespace Protocol {
void begin(Machine* machine);
void update();  // call every loop()
// Called from the 1 kHz timer interrupt (Hmi): moves received USB bytes into a 256-byte buffer, so a long
// command can't overflow the Mega's 64-byte serial buffer while loop() is busy printing or drawing.
void drainRxFromIsr();
}
