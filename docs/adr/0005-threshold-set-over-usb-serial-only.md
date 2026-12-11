# 0005. Threshold changed only over USB serial; no network command path

Status: Accepted.

## Context
The user decides the temperature at which the room is "too hot". The course forbids unauthenticated command
paths. A remote "set threshold" endpoint would be a command channel into the device.

## Decision
The threshold is set from the USB serial console (`THRESH 27.5`, range 0 to 60 C), stored in NVS and
restored after reboot. The device only makes outbound requests and opens no listening port. The server
has no endpoint that sends anything to the device. The threshold is reported in each reading so the dashboard shows it.

## Alternatives considered
- **Dashboard control that pushes the threshold to the device.** Needs authenticated downlink, a listening
  port or polling, and signed commands. More attack surface for a one-room device.
- **Hard-coded threshold.** Not useful to a person with different comfort limits.
- **Buttons and OLED menu.** Possible later; the serial console was faster to build and test.

## Consequences
- The network cannot change what the device does. Elevation of privilege over the network is closed.
- Changing the threshold needs a cable and a computer, and the console has no login (anyone with physical
  access can change it). Accepted; documented as a weakness.
- The mute button (GPIO32) is a local, physical control only.
