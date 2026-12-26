## ADDED Requirements

### Requirement: Windows parent identity is best effort
For each present device the Windows backend SHALL attempt to read its direct parent instance identifier through the native device tree. A successfully read nonempty identifier SHALL populate the existing shared `Device.parent` using the same identity derivation as that parent's enumerated `Device.id`. Parent lookup, sizing, read, or decoding failure (including an invalid length, missing terminator or empty identifier) SHALL leave the parent unset without dropping or degrading the device or aborting enumeration of other devices. A parent id that does not resolve in the current inventory SHALL NOT confer search context or cause omission or suffixing. A removal record mapped by instance id alone SHALL remain unchanged.

#### Scenario: Parent uses the same public device identity
- **WHEN** a Windows device and its reported parent are enumerated
- **THEN** the child's `parent` in inventory JSON and `Parent:` in CLI detail contain the parent's existing device id; GUI and CLI Driver views use the same relationship to group eligible USB interfaces without displaying native property keys

#### Scenario: A failed native parent read never loses inventory
- **WHEN** the native parent lookup, size query or ID read fails, the size cannot accommodate a valid terminated ID, or the result is empty, unterminated or cannot be converted
- **THEN** that child has no parent, its other data and state remain intact, and subsequent devices still appear; no marker or placeholder parent is exposed
