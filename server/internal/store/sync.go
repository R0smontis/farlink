package store

import (
	"database/sql"
	"encoding/json"
	"errors"
	"strings"
	"time"
)

type AccountDevice struct {
	UserID           int64    `json:"-"`
	DeviceID         string   `json:"device_id"`
	PublicKey        string   `json:"public_key"`
	Fingerprint      string   `json:"fingerprint"`
	HostName         string   `json:"host_name"`
	Alias            string   `json:"alias"`
	Groups           []string `json:"groups"`
	Platform         string   `json:"platform"`
	AutoTrustEnabled bool     `json:"auto_trust_enabled"`
	Online           bool     `json:"online"`
	LastSeen         int64    `json:"last_seen"`
	CreatedAt        int64    `json:"created_at"`
	UpdatedAt        int64    `json:"updated_at"`
}

type AccountGroup struct {
	ID        int64  `json:"id"`
	UserID    int64  `json:"-"`
	Name      string `json:"name"`
	SortOrder int    `json:"sort_order"`
	CreatedAt int64  `json:"created_at"`
	UpdatedAt int64  `json:"updated_at"`
}

// UpsertAccountDevice binds a verified Ed25519 device to userID.
// Returns isNew=true when this device was not previously bound to userID.
func (s *Store) UpsertAccountDevice(d AccountDevice, now time.Time) (result AccountDevice, isNew bool, err error) {
	ts := now.Unix()
	if d.Groups == nil {
		d.Groups = []string{}
	}
	groupsRaw, _ := json.Marshal(d.Groups)

	// Check if this public_key is already bound to a different user; remove old binding on explicit authenticated re-bind.
	var prevUserID int64
	var prevDeviceID string
	err = s.db.QueryRow(
		`SELECT user_id, device_id FROM account_devices WHERE public_key = ?`, d.PublicKey,
	).Scan(&prevUserID, &prevDeviceID)
	if err == nil {
		if prevUserID != d.UserID || prevDeviceID != d.DeviceID {
			_, _ = s.db.Exec(`DELETE FROM account_devices WHERE public_key = ?`, d.PublicKey)
			_, _ = s.db.Exec(`UPDATE user_sessions SET revoked = 1 WHERE public_key = ? AND user_id = ?`, d.PublicKey, prevUserID)
			isNew = true
		} else {
			isNew = false
		}
	} else if errors.Is(err, sql.ErrNoRows) {
		isNew = true
	} else {
		return AccountDevice{}, false, err
	}

	autoInt := 0
	if d.AutoTrustEnabled {
		autoInt = 1
	}

	if isNew {
		_, err = s.db.Exec(
			`INSERT INTO account_devices (user_id, device_id, public_key, fingerprint, host_name, alias, groups_json, platform, auto_trust_enabled, last_seen, created_at, updated_at)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
			 ON CONFLICT(user_id, device_id) DO UPDATE SET
			   public_key = excluded.public_key,
			   fingerprint = excluded.fingerprint,
			   host_name = CASE WHEN excluded.host_name != '' THEN excluded.host_name ELSE account_devices.host_name END,
			   platform = CASE WHEN excluded.platform != '' THEN excluded.platform ELSE account_devices.platform END,
			   last_seen = excluded.last_seen,
			   updated_at = excluded.updated_at`,
			d.UserID, d.DeviceID, d.PublicKey, d.Fingerprint, d.HostName, d.Alias, string(groupsRaw), d.Platform, autoInt, ts, ts, ts,
		)
	} else {
		_, err = s.db.Exec(
			`UPDATE account_devices
			 SET host_name = CASE WHEN ? != '' THEN ? ELSE host_name END,
			     platform = CASE WHEN ? != '' THEN ? ELSE platform END,
			     last_seen = ?, updated_at = ?
			 WHERE user_id = ? AND device_id = ?`,
			d.HostName, d.HostName, d.Platform, d.Platform, ts, ts, d.UserID, d.DeviceID,
		)
	}
	if err != nil {
		return AccountDevice{}, false, err
	}
	loaded, err := s.GetAccountDevice(d.UserID, d.DeviceID)
	if err != nil {
		return AccountDevice{}, false, err
	}
	return *loaded, isNew, nil
}

func (s *Store) GetAccountDevice(userID int64, deviceID string) (*AccountDevice, error) {
	row := s.db.QueryRow(
		`SELECT user_id, device_id, public_key, fingerprint, host_name, alias, groups_json, platform, auto_trust_enabled, last_seen, created_at, updated_at
		 FROM account_devices WHERE user_id = ? AND device_id = ?`,
		userID, deviceID,
	)
	return scanAccountDevice(row)
}

func (s *Store) GetAccountDeviceByPublicKey(publicKey string) (*AccountDevice, error) {
	if publicKey == "" {
		return nil, ErrNotFound
	}
	row := s.db.QueryRow(
		`SELECT user_id, device_id, public_key, fingerprint, host_name, alias, groups_json, platform, auto_trust_enabled, last_seen, created_at, updated_at
		 FROM account_devices WHERE public_key = ?`,
		publicKey,
	)
	return scanAccountDevice(row)
}

func (s *Store) GetAccountDeviceByDeviceID(deviceID string) (*AccountDevice, error) {
	row := s.db.QueryRow(
		`SELECT user_id, device_id, public_key, fingerprint, host_name, alias, groups_json, platform, auto_trust_enabled, last_seen, created_at, updated_at
		 FROM account_devices WHERE device_id = ?`,
		deviceID,
	)
	return scanAccountDevice(row)
}

func scanAccountDevice(scanner interface{ Scan(dest ...any) error }) (*AccountDevice, error) {
	var d AccountDevice
	var groupsRaw string
	var autoInt int
	if err := scanner.Scan(&d.UserID, &d.DeviceID, &d.PublicKey, &d.Fingerprint,
		&d.HostName, &d.Alias, &groupsRaw, &d.Platform, &autoInt,
		&d.LastSeen, &d.CreatedAt, &d.UpdatedAt); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			return nil, ErrNotFound
		}
		return nil, err
	}
	d.AutoTrustEnabled = autoInt != 0
	if err := json.Unmarshal([]byte(groupsRaw), &d.Groups); err != nil || d.Groups == nil {
		d.Groups = []string{}
	}
	return &d, nil
}

func (s *Store) ListAccountDevices(userID int64) ([]AccountDevice, error) {
	rows, err := s.db.Query(
		`SELECT user_id, device_id, public_key, fingerprint, host_name, alias, groups_json, platform, auto_trust_enabled, last_seen, created_at, updated_at
		 FROM account_devices WHERE user_id = ? ORDER BY created_at ASC`,
		userID,
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]AccountDevice, 0)
	for rows.Next() {
		d, err := scanAccountDevice(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, *d)
	}
	return out, rows.Err()
}

// UpdateAccountDevice patches alias, host_name, platform, groups, and/or auto_trust_enabled.
type AccountDevicePatch struct {
	HostName         *string
	Alias            *string
	Platform         *string
	Groups           *[]string
	AutoTrustEnabled *bool
}

func (s *Store) UpdateAccountDevice(userID int64, deviceID string, patch AccountDevicePatch, now time.Time) (*AccountDevice, error) {
	cur, err := s.GetAccountDevice(userID, deviceID)
	if err != nil {
		return nil, err
	}
	if patch.HostName != nil {
		cur.HostName = strings.TrimSpace(*patch.HostName)
	}
	if patch.Alias != nil {
		cur.Alias = strings.TrimSpace(*patch.Alias)
	}
	if patch.Platform != nil {
		cur.Platform = strings.TrimSpace(*patch.Platform)
	}
	if patch.Groups != nil {
		clean := make([]string, 0, len(*patch.Groups))
		seen := make(map[string]struct{}, len(*patch.Groups))
		for _, g := range *patch.Groups {
			g = strings.TrimSpace(g)
			if g == "" || len(g) > 64 {
				continue
			}
			if _, dup := seen[g]; !dup {
				seen[g] = struct{}{}
				clean = append(clean, g)
			}
		}
		cur.Groups = clean
	}
	if patch.AutoTrustEnabled != nil {
		cur.AutoTrustEnabled = *patch.AutoTrustEnabled
	}
	groupsRaw, _ := json.Marshal(cur.Groups)
	autoInt := 0
	if cur.AutoTrustEnabled {
		autoInt = 1
	}
	ts := now.Unix()
	_, err = s.db.Exec(
		`UPDATE account_devices
		 SET host_name = ?, alias = ?, groups_json = ?, platform = ?, auto_trust_enabled = ?, updated_at = ?
		 WHERE user_id = ? AND device_id = ?`,
		cur.HostName, cur.Alias, string(groupsRaw), cur.Platform, autoInt, ts, userID, deviceID,
	)
	if err != nil {
		return nil, err
	}
	cur.UpdatedAt = ts
	return cur, nil
}

// DeleteAccountDevice removes the device from the account and revokes its sessions.
func (s *Store) DeleteAccountDevice(userID int64, deviceID string) (*AccountDevice, error) {
	dev, err := s.GetAccountDevice(userID, deviceID)
	if err != nil {
		return nil, err
	}
	tx, err := s.db.Begin()
	if err != nil {
		return nil, err
	}
	defer tx.Rollback()
	if _, err := tx.Exec(`DELETE FROM account_devices WHERE user_id = ? AND device_id = ?`, userID, deviceID); err != nil {
		return nil, err
	}
	if _, err := tx.Exec(`UPDATE user_sessions SET revoked = 1 WHERE user_id = ? AND device_id = ?`, userID, deviceID); err != nil {
		return nil, err
	}
	if err := tx.Commit(); err != nil {
		return nil, err
	}
	return dev, nil
}

// ListTrustMeshPeers returns peer devices in the same account that have auto_trust_enabled=true.
func (s *Store) ListTrustMeshPeers(userID int64, excludeDeviceID string) ([]AccountDevice, error) {
	all, err := s.ListAccountDevices(userID)
	if err != nil {
		return nil, err
	}
	out := make([]AccountDevice, 0, len(all))
	for _, d := range all {
		if d.DeviceID == excludeDeviceID {
			continue
		}
		if d.AutoTrustEnabled {
			out = append(out, d)
		}
	}
	return out, nil
}

// Group CRUD
func (s *Store) ListAccountGroups(userID int64) ([]AccountGroup, error) {
	rows, err := s.db.Query(
		`SELECT id, user_id, name, sort_order, created_at, updated_at
		 FROM account_groups WHERE user_id = ? ORDER BY sort_order ASC, id ASC`,
		userID,
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]AccountGroup, 0)
	for rows.Next() {
		var g AccountGroup
		if err := rows.Scan(&g.ID, &g.UserID, &g.Name, &g.SortOrder, &g.CreatedAt, &g.UpdatedAt); err != nil {
			return nil, err
		}
		out = append(out, g)
	}
	return out, rows.Err()
}

func (s *Store) CreateAccountGroup(userID int64, name string, sortOrder int, now time.Time) (*AccountGroup, error) {
	name = strings.TrimSpace(name)
	if name == "" || len(name) > 64 {
		return nil, errors.New("group name must be 1..64 characters")
	}
	ts := now.Unix()
	res, err := s.db.Exec(
		`INSERT INTO account_groups (user_id, name, sort_order, created_at, updated_at) VALUES (?, ?, ?, ?, ?)`,
		userID, name, sortOrder, ts, ts,
	)
	if err != nil {
		if strings.Contains(strings.ToLower(err.Error()), "unique") {
			return nil, ErrConflict
		}
		return nil, err
	}
	id, _ := res.LastInsertId()
	return &AccountGroup{ID: id, UserID: userID, Name: name, SortOrder: sortOrder, CreatedAt: ts, UpdatedAt: ts}, nil
}

func (s *Store) UpdateAccountGroup(userID, groupID int64, name string, sortOrder int, now time.Time) (*AccountGroup, error) {
	name = strings.TrimSpace(name)
	if name == "" || len(name) > 64 {
		return nil, errors.New("group name must be 1..64 characters")
	}
	ts := now.Unix()
	res, err := s.db.Exec(
		`UPDATE account_groups SET name = ?, sort_order = ?, updated_at = ? WHERE id = ? AND user_id = ?`,
		name, sortOrder, ts, groupID, userID,
	)
	if err != nil {
		if strings.Contains(strings.ToLower(err.Error()), "unique") {
			return nil, ErrConflict
		}
		return nil, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return nil, ErrNotFound
	}
	return &AccountGroup{ID: groupID, UserID: userID, Name: name, SortOrder: sortOrder, UpdatedAt: ts}, nil
}

func (s *Store) DeleteAccountGroup(userID, groupID int64) error {
	res, err := s.db.Exec(`DELETE FROM account_groups WHERE id = ? AND user_id = ?`, groupID, userID)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}
