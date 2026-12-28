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
	WakeMAC          string   `json:"wake_mac"`
	WakeMACInferred  bool     `json:"wake_mac_inferred,omitempty"`
	QuickLaunchJSON  string   `json:"quick_launch_json,omitempty"`
	DeviceInfoJSON   string   `json:"device_info_json,omitempty"`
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
	a.wake_mac, a.quick_launch_json, a.device_info_json, a.alias, a.groups_json, a.platform, a.auto_trust_enabled, a.last_seen, a.created_at, a.updated_at
	FROM account_devices a JOIN signal_devices d USING (device_id, public_key)`

const returningDevice = ` RETURNING user_id, device_id, public_key, fingerprint, host_name, wake_mac,
	quick_launch_json, device_info_json, alias, groups_json, platform, auto_trust_enabled, last_seen, created_at, updated_at`

type AccountBindingChange struct {
	Device  *AccountDevice
	Joined  bool
	Updated bool
	Revoked []AccountDevice
}

func accountHostName(value string) string {
	value = strings.TrimSpace(value)
	switch strings.ToLower(strings.TrimSuffix(value, ".")) {
	case "localhost", "localhost.localdomain", "android", "unknown":
		return ""
	}
	return value
}

var ErrInvalidWakeMAC = errors.New("an individual Ethernet MAC address is required")

func accountWakeMAC(value string) (string, error) {
	if strings.TrimSpace(value) == "" {
		return "", nil
	}
	mac := RouterMAC(value)
	if mac == "" {
		return "", ErrInvalidWakeMAC
	}
	return mac, nil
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
	wakeMAC, err := accountWakeMAC(d.WakeMAC)
	if err != nil {
		return nil, err
	}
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
	var previous AccountDevice
	err = tx.QueryRow(`SELECT host_name, wake_mac, quick_launch_json, device_info_json, alias, platform, auto_trust_enabled FROM account_devices
		WHERE user_id = ? AND device_id = ?`, d.UserID, d.DeviceID).Scan(
		&previous.HostName, &previous.WakeMAC, &previous.QuickLaunchJSON, &previous.DeviceInfoJSON, &previous.Alias, &previous.Platform, &previous.AutoTrustEnabled)
	joined := errors.Is(err, sql.ErrNoRows)
	if err != nil && !joined {
		return nil, err
	}
	// Honor a local opt-out at login. Re-enabling an existing opt-out uses the device setting.
	ts := now.Unix()
	device, err := scanAccountDevice(tx.QueryRow(`INSERT INTO account_devices
		(user_id, device_id, public_key, fingerprint, host_name, wake_mac, quick_launch_json, device_info_json, alias, platform, auto_trust_enabled, last_seen, created_at, updated_at)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
		ON CONFLICT(user_id, device_id) DO UPDATE SET
			host_name = COALESCE(NULLIF(excluded.host_name, ''), host_name),
			wake_mac = COALESCE(NULLIF(excluded.wake_mac, ''), wake_mac),
			quick_launch_json = COALESCE(NULLIF(excluded.quick_launch_json, ''), quick_launch_json),
			device_info_json = COALESCE(NULLIF(excluded.device_info_json, ''), device_info_json),
			alias = COALESCE(NULLIF(excluded.alias, ''), alias),
			platform = COALESCE(NULLIF(excluded.platform, ''), platform),
			auto_trust_enabled = auto_trust_enabled AND excluded.auto_trust_enabled,
			last_seen = excluded.last_seen, updated_at = excluded.updated_at`+returningDevice,
		d.UserID, d.DeviceID, d.PublicKey, d.Fingerprint, accountHostName(d.HostName), wakeMAC,
		d.QuickLaunchJSON, d.DeviceInfoJSON, strings.TrimSpace(d.Alias), d.Platform, d.AutoTrustEnabled, ts, ts, ts))
	if err != nil {
		return nil, err
	}
	if err := tx.Commit(); err != nil {
		return nil, err
	}
	updated := !joined && (previous.HostName != device.HostName || previous.WakeMAC != device.WakeMAC ||
		previous.QuickLaunchJSON != device.QuickLaunchJSON || previous.DeviceInfoJSON != device.DeviceInfoJSON ||
		previous.Alias != device.Alias || previous.Platform != device.Platform || previous.AutoTrustEnabled != device.AutoTrustEnabled)
	return &AccountBindingChange{Device: device, Joined: joined, Updated: updated, Revoked: removed}, nil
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
		&d.HostName, &d.WakeMAC, &d.QuickLaunchJSON, &d.DeviceInfoJSON, &d.Alias, &groupsRaw, &d.Platform, &autoInt,
		&d.LastSeen, &d.CreatedAt, &d.UpdatedAt); err != nil {
		if errors.Is(err, sql.ErrNoRows) {
			return nil, ErrNotFound
		}
		return nil, err
	}
	d.HostName = accountHostName(d.HostName) // Older databases may still contain placeholders.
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

type AccountDevicePatch struct {
	HostName         *string
	WakeMAC          *string
	QuickLaunchJSON  *string
	DeviceInfoJSON   *string
	Alias            *string
	Platform         *string
	Groups           *[]string
	AutoTrustEnabled *bool
}

func (s *Store) UpdateAccountDevice(userID int64, deviceID string, patch AccountDevicePatch, now time.Time) (*AccountDevice, error) {
	var hostName, wakeMAC string
	if patch.HostName != nil {
		hostName = accountHostName(*patch.HostName)
	}
	if patch.WakeMAC != nil {
		var err error
		wakeMAC, err = accountWakeMAC(*patch.WakeMAC)
		if err != nil {
			return nil, err
		}
	}
	var quickLaunchJSON, deviceInfoJSON, alias, platform, groups *string
	if patch.QuickLaunchJSON != nil {
		value := *patch.QuickLaunchJSON
		quickLaunchJSON = &value
	}
	if patch.DeviceInfoJSON != nil {
		value := strings.TrimSpace(*patch.DeviceInfoJSON)
		if len(value) <= 4096 {
			deviceInfoJSON = &value
		}
	}
	if patch.Alias != nil {
		value := strings.TrimSpace(*patch.Alias)
		alias = &value
	}
	if patch.Platform != nil {
		value := strings.TrimSpace(*patch.Platform)
		platform = &value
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
		raw, err := json.Marshal(clean)
		if err != nil {
			return nil, err
		}
		value := string(raw)
		groups = &value
	}
	// Apply only supplied fields so a concurrent self-sync cannot undo an alias edit.
	row := s.db.QueryRow(`UPDATE account_devices SET
		host_name = COALESCE(NULLIF(?, ''), host_name), wake_mac = COALESCE(NULLIF(?, ''), wake_mac),
		quick_launch_json = COALESCE(?, quick_launch_json),
		device_info_json = COALESCE(?, device_info_json),
		alias = COALESCE(?, alias), groups_json = COALESCE(?, groups_json), platform = COALESCE(?, platform),
		auto_trust_enabled = COALESCE(?, auto_trust_enabled), updated_at = ?
		WHERE user_id = ? AND device_id = ? AND EXISTS (SELECT 1 FROM signal_devices d
			WHERE d.device_id = account_devices.device_id AND d.public_key = account_devices.public_key)`+returningDevice,
		hostName, wakeMAC, quickLaunchJSON, deviceInfoJSON, alias, groups, platform, patch.AutoTrustEnabled, now.Unix(), userID, deviceID)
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

// TrustedDevicePair checks both current ID/key bindings and trust settings in one snapshot.
func (s *Store) TrustedDevicePair(fromID, fromKey, toID, toKey string) (bool, error) {
	var trusted bool
	err := s.db.QueryRow(`SELECT EXISTS (
		SELECT 1 FROM account_devices a
		JOIN signal_devices src ON src.device_id = a.device_id AND src.public_key = a.public_key
		JOIN account_devices b ON b.user_id = a.user_id AND b.device_id != a.device_id
		JOIN signal_devices dst ON dst.device_id = b.device_id AND dst.public_key = b.public_key
		WHERE a.device_id = ? AND a.public_key = ? AND b.device_id = ? AND b.public_key = ?
			AND a.auto_trust_enabled = 1 AND b.auto_trust_enabled = 1
	)`, fromID, fromKey, toID, toKey).Scan(&trusted)
	return trusted, err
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
