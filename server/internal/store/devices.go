package store

import (
	"crypto/rand"
	"database/sql"
	"errors"
	"fmt"
	"math/big"
	"time"

	"github.com/R0smontis/farlink/server/internal/auth"
)

var (
	ErrNotFound = errors.New("not found")
	ErrConflict = errors.New("conflict")
)

type SignalDevice struct {
	DeviceID     string
	PasswordHash string
	PublicKey    string
	Platform     string
	Version      string
	LastSeen     int64
	CreatedAt    int64
}

// AllocateDeviceID creates a fresh unique 9-digit device ID (100000000..999999999)
// with a generated password and optional Ed25519 public key.
func (s *Store) AllocateDevice(publicKey string, now time.Time) (deviceID, plainPassword string, err error) {
	plainPassword, err = auth.RandomDevicePassword()
	if err != nil {
		return "", "", err
	}
	pwHash, err := auth.HashPassword(plainPassword)
	if err != nil {
		return "", "", err
	}
	var pubArg any
	if publicKey != "" {
		pubArg = publicKey
	}
	ts := now.Unix()
	maxVal := big.NewInt(900000000)
	for range 32 {
		n, rerr := rand.Int(rand.Reader, maxVal)
		if rerr != nil {
			return "", "", rerr
		}
		candidate := fmt.Sprintf("%09d", 100000000+n.Int64())
		_, ierr := s.db.Exec(
			`INSERT INTO signal_devices (device_id, password_hash, public_key, last_seen, created_at)
			 VALUES (?, ?, ?, ?, ?)`,
			candidate, pwHash, pubArg, ts, ts,
		)
		if ierr == nil {
			return candidate, plainPassword, nil
		}
		// Retry on duplicate device_id; fail immediately if public_key already exists.
		if publicKey != "" {
			if existing, gerr := s.GetDeviceByPublicKey(publicKey); gerr == nil && existing != nil {
				return "", "", ErrConflict
			}
		}
	}
	return "", "", errors.New("failed to allocate unique device id")
}

// RegisterDevice creates or updates a specific 9-digit device ID with password and optional public key.
func (s *Store) RegisterDevice(deviceID, plainPassword, publicKey string, now time.Time) error {
	pwHash, err := auth.HashPassword(plainPassword)
	if err != nil {
		return err
	}
	var pubArg any
	if publicKey != "" {
		pubArg = publicKey
	}
	ts := now.Unix()
	_, err = s.db.Exec(
		`INSERT INTO signal_devices (device_id, password_hash, public_key, last_seen, created_at)
		 VALUES (?, ?, ?, ?, ?)`,
		deviceID, pwHash, pubArg, ts, ts,
	)
	return err
}

func (s *Store) GetDevice(deviceID string) (*SignalDevice, error) {
	row := s.db.QueryRow(
		`SELECT device_id, password_hash, COALESCE(public_key, ''), platform, version, last_seen, created_at
		 FROM signal_devices WHERE device_id = ?`,
		deviceID,
	)
	var d SignalDevice
	if err := row.Scan(&d.DeviceID, &d.PasswordHash, &d.PublicKey, &d.Platform, &d.Version, &d.LastSeen, &d.CreatedAt); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			return nil, ErrNotFound
		}
		return nil, err
	}
	return &d, nil
}

func (s *Store) GetDeviceByPublicKey(publicKey string) (*SignalDevice, error) {
	if publicKey == "" {
		return nil, ErrNotFound
	}
	row := s.db.QueryRow(
		`SELECT device_id, password_hash, COALESCE(public_key, ''), platform, version, last_seen, created_at
		 FROM signal_devices WHERE public_key = ?`,
		publicKey,
	)
	var d SignalDevice
	if err := row.Scan(&d.DeviceID, &d.PasswordHash, &d.PublicKey, &d.Platform, &d.Version, &d.LastSeen, &d.CreatedAt); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			return nil, ErrNotFound
		}
		return nil, err
	}
	return &d, nil
}

func (s *Store) BindDevicePublicKey(deviceID, publicKey string, now time.Time) ([]AccountDevice, error) {
	tx, err := s.db.Begin()
	if err != nil {
		return nil, err
	}
	defer tx.Rollback()
	if _, err := tx.Exec(`UPDATE signal_devices SET public_key = ?, last_seen = ? WHERE device_id = ?`, publicKey, now.Unix(), deviceID); err != nil {
		return nil, err
	}
	removed, err := removeAccountBindings(tx, `device_id = ? AND public_key != ?`, deviceID, publicKey)
	if err != nil {
		return nil, err
	}
	if err := tx.Commit(); err != nil {
		return nil, err
	}
	return removed, nil
}

func (s *Store) UpdateDevicePassword(deviceID, newPlainPassword string, now time.Time) error {
	pwHash, err := auth.HashPassword(newPlainPassword)
	if err != nil {
		return err
	}
	tx, err := s.db.Begin()
	if err != nil {
		return err
	}
	defer tx.Rollback()
	res, err := tx.Exec(
		`UPDATE signal_devices SET password_hash = ?, last_seen = ? WHERE device_id = ?`,
		pwHash, now.Unix(), deviceID,
	)
	if err != nil {
		return err
	}
	n, _ := res.RowsAffected()
	if n == 0 {
		return ErrNotFound
	}
	if _, err := tx.Exec(`DELETE FROM reconnect_tokens WHERE device_id = ?`, deviceID); err != nil {
		return err
	}
	return tx.Commit()
}

func (s *Store) UpdateDeviceClientInfo(deviceID, platform, version string, now time.Time) error {
	_, err := s.db.Exec(
		`UPDATE signal_devices SET platform = ?, version = ?, last_seen = ? WHERE device_id = ?`,
		platform, version, now.Unix(), deviceID,
	)
	return err
}

func (s *Store) TouchDevice(deviceID string, now time.Time) error {
	_, err := s.db.Exec(`UPDATE signal_devices SET last_seen = ? WHERE device_id = ?`, now.Unix(), deviceID)
	return err
}

func (s *Store) IssueReconnectToken(deviceID string, ttlSec int, now time.Time) (token string, expiresAt int64, err error) {
	token, err = auth.RandomHex(32)
	if err != nil {
		return "", 0, err
	}
	expiresAt = now.Add(time.Duration(ttlSec) * time.Second).Unix()
	hash := auth.HashToken(token)
	_, err = s.db.Exec(
		`INSERT INTO reconnect_tokens (token_hash, device_id, expires_at, created_at) VALUES (?, ?, ?, ?)`,
		hash, deviceID, expiresAt, now.Unix(),
	)
	if err != nil {
		return "", 0, err
	}
	return token, expiresAt, nil
}

func (s *Store) ValidateReconnectToken(deviceID, token string, now time.Time) (expiresAt int64, ok bool) {
	if !auth.IsLowerHex(token, 32) {
		return 0, false
	}
	hash := auth.HashToken(token)
	var exp int64
	err := s.db.QueryRow(
		`SELECT expires_at FROM reconnect_tokens WHERE token_hash = ? AND device_id = ?`,
		hash, deviceID,
	).Scan(&exp)
	if err != nil || exp <= now.Unix() {
		return 0, false
	}
	return exp, true
}

func (s *Store) RevokeReconnectTokens(deviceID string) error {
	_, err := s.db.Exec(`DELETE FROM reconnect_tokens WHERE device_id = ?`, deviceID)
	return err
}
