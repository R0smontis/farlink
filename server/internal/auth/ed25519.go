package auth

import (
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"strconv"
	"time"
)

// IsLowerHex checks that s is exactly expectedBytes*2 lowercase hex characters.
func IsLowerHex(s string, expectedBytes int) bool {
	if len(s) != expectedBytes*2 {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
			return false
		}
	}
	return true
}

// Fingerprint computes the SHA-256 hex digest of a raw 32-byte Ed25519 public key,
// matching Farlink's TrustedDevices::Fingerprint().
func Fingerprint(publicKeyHex string) (string, error) {
	if !IsLowerHex(publicKeyHex, ed25519.PublicKeySize) {
		return "", errors.New("invalid ed25519 public key hex")
	}
	raw, err := hex.DecodeString(publicKeyHex)
	if err != nil {
		return "", err
	}
	sum := sha256.Sum256(raw)
	return hex.EncodeToString(sum[:]), nil
}

// VerifyEd25519 verifies a raw hex-encoded Ed25519 signature over transcript.
func VerifyEd25519(publicKeyHex string, transcript []byte, signatureHex string) bool {
	if !IsLowerHex(publicKeyHex, ed25519.PublicKeySize) ||
		!IsLowerHex(signatureHex, ed25519.SignatureSize) {
		return false
	}
	pub, err := hex.DecodeString(publicKeyHex)
	if err != nil || len(pub) != ed25519.PublicKeySize {
		return false
	}
	sig, err := hex.DecodeString(signatureHex)
	if err != nil || len(sig) != ed25519.SignatureSize {
		return false
	}
	return ed25519.Verify(ed25519.PublicKey(pub), transcript, sig)
}

// DeviceLoginTranscript builds the exact compact JSON array signed by
// Farlink desktop's DeviceLogin::Exchange ("crossdesk.device-login.v1").
func DeviceLoginTranscript(deviceID, publicKeyHex, nonceHex string) ([]byte, error) {
	return json.Marshal([]string{"crossdesk.device-login.v1", deviceID, publicKeyHex, nonceHex})
}

// VerifyDeviceLogin verifies a crossdesk.device-login.v1 Ed25519 challenge response.
func VerifyDeviceLogin(deviceID, publicKeyHex, nonceHex, signatureHex string) bool {
	if !IsLowerHex(nonceHex, 32) {
		return false
	}
	transcript, err := DeviceLoginTranscript(deviceID, publicKeyHex, nonceHex)
	if err != nil {
		return false
	}
	return VerifyEd25519(publicKeyHex, transcript, signatureHex)
}

// AccountBindTranscript builds the canonical domain-separated transcript signed
// when binding a device's Ed25519 key to an account during login/register.
func AccountBindTranscript(username, deviceID, publicKeyHex string, timestamp int64) ([]byte, error) {
	return json.Marshal([]string{
		"farlink.account-bind.v1",
		username,
		deviceID,
		publicKeyHex,
		strconv.FormatInt(timestamp, 10),
	})
}

// VerifyAccountBind checks timestamp freshness (±5 minutes) and Ed25519 signature.
func VerifyAccountBind(username, deviceID, publicKeyHex string, timestamp int64, signatureHex string, now time.Time) bool {
	diff := now.Unix() - timestamp
	if diff < -300 || diff > 300 {
		return false
	}
	transcript, err := AccountBindTranscript(username, deviceID, publicKeyHex, timestamp)
	if err != nil {
		return false
	}
	return VerifyEd25519(publicKeyHex, transcript, signatureHex)
}
