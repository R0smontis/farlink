package store

import (
	"database/sql"
	"errors"
	"strings"
	"time"

	"github.com/R0smontis/farlink/server/internal/auth"
)

type User struct {
	ID           int64
	Username     string
	PasswordHash string
	IsAdmin      bool
	Disabled     bool
	TOTPSecret   string
	TOTPEnabled  bool
	CreatedAt    int64
	UpdatedAt    int64
}

type Invite struct {
	CodeHash   string
	CodePrefix string
	CreatedBy  string
	MaxUses    int
	UsedCount  int
	ExpiresAt  int64
	CreatedAt  int64
}

type UserSession struct {
	ID               int64
	UserID           int64
	DeviceID         string
	PublicKey        string
	AccessExpiresAt  int64
	RefreshExpiresAt int64
	Revoked          bool
	CreatedAt        int64
}

func NormalizeUsername(u string) string {
	return strings.ToLower(strings.TrimSpace(u))
}

func (s *Store) CreateUser(username, plainPassword string, isAdmin bool, now time.Time) (*User, error) {
	norm := NormalizeUsername(username)
	if len(norm) < 3 || len(norm) > 64 {
		return nil, errors.New("username must be 3..64 characters")
	}
	if len(plainPassword) < 8 || len(plainPassword) > 128 {
		return nil, errors.New("password must be 8..128 characters")
	}
	pwHash, err := auth.HashPassword(plainPassword)
	if err != nil {
		return nil, err
	}
	ts := now.Unix()
	adminInt := 0
	if isAdmin {
		adminInt = 1
	}
	res, err := s.db.Exec(
		`INSERT INTO users (username, password_hash, is_admin, disabled, created_at, updated_at)
		 VALUES (?, ?, ?, 0, ?, ?)`,
		norm, pwHash, adminInt, ts, ts,
	)
	if err != nil {
		if strings.Contains(strings.ToLower(err.Error()), "unique") {
			return nil, ErrConflict
		}
		return nil, err
	}
	id, _ := res.LastInsertId()
	return &User{
		ID:           id,
		Username:     norm,
		PasswordHash: pwHash,
		IsAdmin:      isAdmin,
		CreatedAt:    ts,
		UpdatedAt:    ts,
	}, nil
}

func (s *Store) GetUserByUsername(username string) (*User, error) {
	norm := NormalizeUsername(username)
	return s.scanUser(s.db.QueryRow(
		`SELECT id, username, password_hash, is_admin, disabled, totp_secret, totp_enabled, created_at, updated_at
		 FROM users WHERE username = ?`, norm,
	))
}

func (s *Store) GetUserByID(id int64) (*User, error) {
	return s.scanUser(s.db.QueryRow(
		`SELECT id, username, password_hash, is_admin, disabled, totp_secret, totp_enabled, created_at, updated_at
		 FROM users WHERE id = ?`, id,
	))
}

func (s *Store) scanUser(row *sql.Row) (*User, error) {
	var u User
	var adminInt, disabledInt, totpInt int
	err := row.Scan(&u.ID, &u.Username, &u.PasswordHash, &adminInt, &disabledInt,
		&u.TOTPSecret, &totpInt, &u.CreatedAt, &u.UpdatedAt)
	if err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			return nil, ErrNotFound
		}
		return nil, err
	}
	u.IsAdmin = adminInt != 0
	u.Disabled = disabledInt != 0
	u.TOTPEnabled = totpInt != 0
	return &u, nil
}

func (s *Store) ListUsers() ([]User, error) {
	rows, err := s.db.Query(
		`SELECT id, username, password_hash, is_admin, disabled, totp_secret, totp_enabled, created_at, updated_at
		 FROM users ORDER BY id ASC`,
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []User
	for rows.Next() {
		var u User
		var adminInt, disabledInt, totpInt int
		if err := rows.Scan(&u.ID, &u.Username, &u.PasswordHash, &adminInt, &disabledInt,
			&u.TOTPSecret, &totpInt, &u.CreatedAt, &u.UpdatedAt); err != nil {
			return nil, err
		}
		u.IsAdmin = adminInt != 0
		u.Disabled = disabledInt != 0
		u.TOTPEnabled = totpInt != 0
		out = append(out, u)
	}
	return out, rows.Err()
}

func (s *Store) SetUserDisabled(username string, disabled bool, now time.Time) error {
	val := 0
	if disabled {
		val = 1
	}
	res, err := s.db.Exec(
		`UPDATE users SET disabled = ?, updated_at = ? WHERE username = ?`,
		val, now.Unix(), NormalizeUsername(username),
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	if disabled {
		_, _ = s.db.Exec(
			`UPDATE user_sessions SET revoked = 1 WHERE user_id = (SELECT id FROM users WHERE username = ?)`,
			NormalizeUsername(username),
		)
	}
	return nil
}

func (s *Store) ResetUserPassword(username, newPlainPassword string, now time.Time) error {
	if len(newPlainPassword) < 8 || len(newPlainPassword) > 128 {
		return errors.New("password must be 8..128 characters")
	}
	pwHash, err := auth.HashPassword(newPlainPassword)
	if err != nil {
		return err
	}
	res, err := s.db.Exec(
		`UPDATE users SET password_hash = ?, updated_at = ? WHERE username = ?`,
		pwHash, now.Unix(), NormalizeUsername(username),
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

func (s *Store) SetUserTOTPSecret(userID int64, secret string, enabled bool, now time.Time) error {
	en := 0
	if enabled {
		en = 1
	}
	_, err := s.db.Exec(
		`UPDATE users SET totp_secret = ?, totp_enabled = ?, updated_at = ? WHERE id = ?`,
		secret, en, now.Unix(), userID,
	)
	return err
}

// CreateInvite creates a single- or multi-use registration invite code.
// The raw code is returned once and only its SHA-256 hash is stored.
func (s *Store) CreateInvite(createdBy string, maxUses int, ttl time.Duration, now time.Time) (rawCode string, inv Invite, err error) {
	if maxUses <= 0 {
		maxUses = 1
	}
	if ttl <= 0 {
		ttl = 24 * time.Hour
	}
	rawCode, err = auth.RandomHex(16)
	if err != nil {
		return "", Invite{}, err
	}
	inv = Invite{
		CodeHash:   auth.HashToken(rawCode),
		CodePrefix: rawCode[:8],
		CreatedBy:  createdBy,
		MaxUses:    maxUses,
		UsedCount:  0,
		ExpiresAt:  now.Add(ttl).Unix(),
		CreatedAt:  now.Unix(),
	}
	_, err = s.db.Exec(
		`INSERT INTO invites (code_hash, code_prefix, created_by, max_uses, used_count, expires_at, created_at)
		 VALUES (?, ?, ?, ?, 0, ?, ?)`,
		inv.CodeHash, inv.CodePrefix, inv.CreatedBy, inv.MaxUses, inv.ExpiresAt, inv.CreatedAt,
	)
	if err != nil {
		return "", Invite{}, err
	}
	return rawCode, inv, nil
}

func (s *Store) ListInvites() ([]Invite, error) {
	rows, err := s.db.Query(
		`SELECT code_hash, code_prefix, created_by, max_uses, used_count, expires_at, created_at
		 FROM invites ORDER BY created_at DESC`,
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []Invite
	for rows.Next() {
		var inv Invite
		if err := rows.Scan(&inv.CodeHash, &inv.CodePrefix, &inv.CreatedBy, &inv.MaxUses, &inv.UsedCount, &inv.ExpiresAt, &inv.CreatedAt); err != nil {
			return nil, err
		}
		out = append(out, inv)
	}
	return out, rows.Err()
}

// RegisterWithInvite atomically consumes a valid invite code and creates the account.
func (s *Store) RegisterWithInvite(inviteCode, username, plainPassword string, now time.Time) (*User, error) {
	norm := NormalizeUsername(username)
	if len(norm) < 3 || len(norm) > 64 {
		return nil, errors.New("username must be 3..64 characters")
	}
	if len(plainPassword) < 8 || len(plainPassword) > 128 {
		return nil, errors.New("password must be 8..128 characters")
	}
	pwHash, err := auth.HashPassword(plainPassword)
	if err != nil {
		return nil, err
	}

	tx, err := s.db.Begin()
	if err != nil {
		return nil, err
	}
	defer tx.Rollback()

	codeHash := auth.HashToken(strings.TrimSpace(inviteCode))
	res, err := tx.Exec(
		`UPDATE invites SET used_count = used_count + 1
		 WHERE code_hash = ? AND used_count < max_uses AND expires_at > ?`,
		codeHash, now.Unix(),
	)
	if err != nil {
		return nil, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return nil, errors.New("invalid or expired invite code")
	}

	ts := now.Unix()
	ures, err := tx.Exec(
		`INSERT INTO users (username, password_hash, is_admin, disabled, created_at, updated_at)
		 VALUES (?, ?, 0, 0, ?, ?)`,
		norm, pwHash, ts, ts,
	)
	if err != nil {
		if strings.Contains(strings.ToLower(err.Error()), "unique") {
			return nil, ErrConflict
		}
		return nil, err
	}
	id, _ := ures.LastInsertId()
	if err := tx.Commit(); err != nil {
		return nil, err
	}
	return &User{
		ID:           id,
		Username:     norm,
		PasswordHash: pwHash,
		CreatedAt:    ts,
		UpdatedAt:    ts,
	}, nil
}

// CreateSession issues an access + refresh token pair for (userID, deviceID, publicKey).
func (s *Store) CreateSession(userID int64, deviceID, publicKey string, accessTTLSec, refreshTTLSec int, now time.Time) (accessToken, refreshToken string, sess UserSession, err error) {
	return createBoundSession(s.db, userID, deviceID, publicKey, accessTTLSec, refreshTTLSec, now)
}

type sessionDB interface {
	QueryRow(string, ...any) *sql.Row
}

func createBoundSession(db sessionDB, userID int64, deviceID, publicKey string, accessTTLSec, refreshTTLSec int, now time.Time) (accessToken, refreshToken string, sess UserSession, err error) {
	accessToken, err = auth.RandomHex(32)
	if err != nil {
		return "", "", UserSession{}, err
	}
	refreshToken, err = auth.RandomHex(32)
	if err != nil {
		return "", "", UserSession{}, err
	}
	ts := now.Unix()
	accessExp := now.Add(time.Duration(accessTTLSec) * time.Second).Unix()
	refreshExp := now.Add(time.Duration(refreshTTLSec) * time.Second).Unix()
	var id int64
	err = db.QueryRow(`INSERT INTO user_sessions (user_id, device_id, public_key, access_token_hash, refresh_token_hash, access_expires_at, refresh_expires_at, revoked, created_at)
		SELECT a.user_id, a.device_id, a.public_key, ?, ?, ?, ?, 0, ? FROM account_devices a
		JOIN signal_devices d USING(device_id, public_key) JOIN users u ON u.id = a.user_id
		WHERE a.user_id = ? AND a.device_id = ? AND a.public_key = ? AND u.disabled = 0 RETURNING id`,
		auth.HashToken(accessToken), auth.HashToken(refreshToken), accessExp, refreshExp, ts, userID, deviceID, publicKey).Scan(&id)
	if errors.Is(err, sql.ErrNoRows) {
		return "", "", UserSession{}, ErrNotFound
	}
	if err != nil {
		return "", "", UserSession{}, err
	}
	sess = UserSession{
		ID:               id,
		UserID:           userID,
		DeviceID:         deviceID,
		PublicKey:        publicKey,
		AccessExpiresAt:  accessExp,
		RefreshExpiresAt: refreshExp,
		CreatedAt:        ts,
	}
	return accessToken, refreshToken, sess, nil
}

func (s *Store) AuthenticateAccessToken(accessToken string, now time.Time) (*User, *UserSession, error) {
	if !auth.IsLowerHex(accessToken, 32) {
		return nil, nil, ErrNotFound
	}
	var sess UserSession
	err := s.db.QueryRow(
		`SELECT s.id, s.user_id, s.device_id, s.public_key, s.access_expires_at, s.refresh_expires_at, s.created_at
		 FROM user_sessions s JOIN account_devices a USING(user_id, device_id, public_key)
		 JOIN signal_devices d USING(device_id, public_key)
		 WHERE s.access_token_hash = ? AND s.revoked = 0 AND s.access_expires_at > ?`,
		auth.HashToken(accessToken), now.Unix(),
	).Scan(&sess.ID, &sess.UserID, &sess.DeviceID, &sess.PublicKey, &sess.AccessExpiresAt, &sess.RefreshExpiresAt, &sess.CreatedAt)
	if err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			return nil, nil, ErrNotFound
		}
		return nil, nil, err
	}
	u, err := s.GetUserByID(sess.UserID)
	if err != nil || u.Disabled {
		return nil, nil, ErrNotFound
	}
	return u, &sess, nil
}

// RotateSession validates a refresh token, revokes it, and issues a fresh pair.
func (s *Store) RotateSession(refreshToken string, accessTTLSec, refreshTTLSec int, now time.Time) (accessToken, newRefreshToken string, user *User, sess UserSession, err error) {
	if !auth.IsLowerHex(refreshToken, 32) {
		return "", "", nil, UserSession{}, ErrNotFound
	}
	var old UserSession
	tx, err := s.db.Begin()
	if err != nil {
		return "", "", nil, UserSession{}, err
	}
	defer tx.Rollback()
	err = tx.QueryRow(`UPDATE user_sessions SET revoked = 1
		WHERE refresh_token_hash = ? AND revoked = 0 AND refresh_expires_at > ?
		RETURNING user_id, device_id, public_key`, auth.HashToken(refreshToken), now.Unix()).
		Scan(&old.UserID, &old.DeviceID, &old.PublicKey)
	if err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			return "", "", nil, UserSession{}, ErrNotFound
		}
		return "", "", nil, UserSession{}, err
	}
	accessToken, newRefreshToken, sess, err = createBoundSession(tx, old.UserID, old.DeviceID, old.PublicKey, accessTTLSec, refreshTTLSec, now)
	if err != nil {
		return "", "", nil, UserSession{}, err
	}
	if err := tx.Commit(); err != nil {
		return "", "", nil, UserSession{}, err
	}
	u, err := s.GetUserByID(old.UserID)
	if err != nil || u.Disabled {
		return "", "", nil, UserSession{}, ErrNotFound
	}
	return accessToken, newRefreshToken, u, sess, nil
}

func (s *Store) RevokeSession(sessionID int64) error {
	_, err := s.db.Exec(`UPDATE user_sessions SET revoked = 1 WHERE id = ?`, sessionID)
	return err
}

func (s *Store) RevokeDeviceSessions(userID int64, deviceID string) error {
	_, err := s.db.Exec(`UPDATE user_sessions SET revoked = 1 WHERE user_id = ? AND device_id = ?`, userID, deviceID)
	return err
}
