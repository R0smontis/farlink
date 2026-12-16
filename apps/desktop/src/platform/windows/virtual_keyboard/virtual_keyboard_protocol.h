// What the Farlink service and its keyboard driver agree on. Plain C: the
// driver includes this file too.
#ifndef FARLINK_VIRTUAL_KEYBOARD_PROTOCOL_H_
#define FARLINK_VIRTUAL_KEYBOARD_PROTOCOL_H_

#define FARLINK_KEYBOARD_VENDOR_ID 0x4641
#define FARLINK_KEYBOARD_PRODUCT_ID 0x4C4B
#define FARLINK_KEYBOARD_VERSION 0x0100

// Windows reads report 1 from the keyboard: the modifier bits, a reserved
// byte, and the usages of up to six keys that are down.
#define FARLINK_KEYBOARD_INPUT_REPORT 1
#define FARLINK_KEYBOARD_STATE_SIZE 8
#define FARLINK_KEYBOARD_INPUT_SIZE (1 + FARLINK_KEYBOARD_STATE_SIZE)

// The service writes report 2: the same eight bytes, a counter that only
// grows, and an ECDSA P-256 signature over the SHA-256 of both. Programs that
// watch for new HID devices open the control collection before Windows has
// applied its security descriptor, so the driver types only what the service
// signed. The service makes its key when it starts and publishes the public
// half where only administrators can write.
#define FARLINK_KEYBOARD_CONTROL_REPORT 2
#define FARLINK_KEYBOARD_COUNTER_SIZE 4
#define FARLINK_KEYBOARD_SIGNED_SIZE \
  (FARLINK_KEYBOARD_STATE_SIZE + FARLINK_KEYBOARD_COUNTER_SIZE)
#define FARLINK_KEYBOARD_SIGNATURE_SIZE 64
#define FARLINK_KEYBOARD_CONTROL_SIZE \
  (1 + FARLINK_KEYBOARD_SIGNED_SIZE + FARLINK_KEYBOARD_SIGNATURE_SIZE)

// A BCRYPT_ECCPUBLIC_BLOB for P-256 under HKEY_LOCAL_MACHINE.
#define FARLINK_KEYBOARD_REGISTRY_KEY L"SOFTWARE\\Farlink\\VirtualKeyboard"
#define FARLINK_KEYBOARD_PUBLIC_KEY_VALUE L"PublicKey"
#define FARLINK_KEYBOARD_PUBLIC_KEY_SIZE 72

#endif  // FARLINK_VIRTUAL_KEYBOARD_PROTOCOL_H_
