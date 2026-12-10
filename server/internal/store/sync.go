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

const boundDevices = `SELECT a.user_id, a.device_id, a.public_key, a.fingerprint, a.host_name,
	a.alias, a.groups_json, a.platform, a.auto_trust_enabled, a.last_seen, a.created_at, a.updated_at
	FROM account_devices a JOIN signal_devices d USING (device_id, public_key)`

type AccountBindingChange struct {
	Device  *AccountDevice
	Joined  bool
	Revoked []AccountDevice
}

// Remove the bindings and revoke their credentials in the caller's transaction.
func removeAccountBindings(tx *sql.Tx, condition string, args ...any) ([]AccountDevice, error) {
	rows, err := tx.Query(`DELETE FROM account_devices WHERE `+condition+` RETURNING user_id, device_id, public_key`, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var removed []AccountDevice
	for rows.Next() {
		var d AccountDevice
		if err := rows.Scan(&d.UserID, &d.DeviceID, &d.PublicKey); err != nil {
			return nil, err
		}
		removed = append(removed, d)
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	for _, d := range removed {
		if _, err := tx.Exec(`UPDATE user_sessions SET revoked = 1 WHERE user_id = ? AND device_id = ? AND public_key = ?`, d.UserID, d.DeviceID, d.PublicKey); err != nil {
			return nil, err
		}
	}
	return removed, nil
}

// Account login proves key possession. Signaling establishes which host ID owns that key.
func (s *Store) UpsertAccountDevice(d AccountDevice, now time.Time) (*AccountBindingChange, error) {
	tx, err := s.db.Begin()
	if err != nil {
		return nil, err
	}
	defer tx.Rollback()
	var verified bool
	if err := tx.QueryRow(`SELECT EXISTS(SELECT 1 FROM signal_devices WHERE device_id = ? AND public_key = ?)`, d.DeviceID, d.PublicKey).Scan(&verified); err != nil {
		return nil, err
	}
	if !verified {
		return nil, ErrNotFound
	}
	removed, err := removeAccountBindings(tx, `(public_key = ? OR device_id = ?) AND (user_id != ? OR device_id != ? OR public_key != ?)`, d.PublicKey, d.DeviceID, d.UserID, d.DeviceID, d.PublicKey)
	if err != nil {
		return nil, err
	}
	ts := now.Unix()
	insert, err := tx.Exec(`INSERT INTO account_devices (user_id, device_id, public_key, fingerprint, host_name, platform, auto_trust_enabled, last_seen, created_at, updated_at)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(user_id, device_id) DO NOTHING`,
		d.UserID, d.DeviceID, d.PublicKey, d.Fingerprint, d.HostName, d.Platform, d.AutoTrustEnabled, ts, ts, ts)
	if err != nil {
		return nil, err
	}
	added, err := insert.RowsAffected()
	if err != nil {
		return nil, err
	}
	if added == 0 {
		// Honor a local opt-out at login. Re-enabling an existing opt-out uses the device setting.
		_, err = tx.Exec(`UPDATE account_devices SET host_name = COALESCE(NULLIF(?, ''), host_name),
			platform = COALESCE(NULLIF(?, ''), platform), auto_trust_enabled = auto_trust_enabled AND ?,
			last_seen = ?, updated_at = ? WHERE user_id = ? AND device_id = ?`,
			d.HostName, d.Platform, d.AutoTrustEnabled, ts, ts, d.UserID, d.DeviceID)
		if err != nil {
			return nil, err
		}
	}
	device, err := scanAccountDevice(tx.QueryRow(boundDevices+` WHERE a.user_id = ? AND a.device_id = ?`, d.UserID, d.DeviceID))
	if err != nil {
		return nil, err
	}
	if err := tx.Commit(); err != nil {
		return nil, err
	}
	return &AccountBindingChange{Device: device, Joined: added != 0, Revoked: removed}, nil
}

func (s *Store) GetAccountDevice(userID int64, deviceID string) (*AccountDevice, error) {
	row := s.db.QueryRow(
		boundDevices+` WHERE a.user_id = ? AND a.device_id = ?`,
		userID, deviceID,
	)
	return scanAccountDevice(row)
}

func (s *Store) GetAccountDeviceByPublicKey(publicKey string) (*AccountDevice, error) {
	if publicKey == "" {
		return nil, ErrNotFound
	}
	row := s.db.QueryRow(
		boundDevices+` WHERE a.public_key = ?`,
		publicKey,
	)
	return scanAccountDevice(row)
}

func (s *Store) GetAccountDeviceByDeviceID(deviceID string) (*AccountDevice, error) {
	row := s.db.QueryRow(
		boundDevices+` WHERE a.device_id = ?`,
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
	return s.accountDevices(boundDevices+` WHERE a.user_id = ? ORDER BY a.created_at ASC`, userID)
}

func (s *Store) accountDevices(query string, args ...any) ([]AccountDevice, error) {
	rows, err := s.db.Query(query, args...)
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
	groupsRaw, _ := json.Marshal(cur.Groups)
	ts := now.Unix()
	row := s.db.QueryRow(`UPDATE account_devices SET host_name = ?, alias = ?, groups_json = ?, platform = ?,
		auto_trust_enabled = COALESCE(?, auto_trust_enabled), updated_at = ?
		WHERE user_id = ? AND device_id = ? AND public_key = ?
		RETURNING user_id, device_id, public_key, fingerprint, host_name, alias, groups_json, platform, auto_trust_enabled, last_seen, created_at, updated_at`,
		cur.HostName, cur.Alias, string(groupsRaw), cur.Platform, patch.AutoTrustEnabled, ts, userID, deviceID, cur.PublicKey)
	return scanAccountDevice(row)
}

// DeleteAccountDevice removes the device from the account and revokes its sessions.
func (s *Store) DeleteAccountDevice(userID int64, deviceID string) (*AccountDevice, error) {
	tx, err := s.db.Begin()
	if err != nil {
		return nil, err
	}
	defer tx.Rollback()
	removed, err := removeAccountBindings(tx, `user_id = ? AND device_id = ?`, userID, deviceID)
	if err != nil {
		return nil, err
	}
	if len(removed) == 0 {
		return nil, ErrNotFound
	}
	if err := tx.Commit(); err != nil {
		return nil, err
	}
	return &removed[0], nil
}

// ListTrustMeshPeers returns peer devices in the same account that have auto_trust_enabled=true.
func (s *Store) ListTrustMeshPeers(userID int64, excludeDeviceID string) ([]AccountDevice, error) {
	return s.accountDevices(boundDevices+` WHERE a.user_id = ? AND a.device_id != ? AND a.auto_trust_enabled = 1
		AND EXISTS (SELECT 1 FROM account_devices self JOIN signal_devices d USING(device_id, public_key)
			WHERE self.user_id = a.user_id AND self.device_id = ? AND self.auto_trust_enabled = 1)
		ORDER BY a.created_at ASC`, userID, excludeDeviceID, excludeDeviceID)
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
