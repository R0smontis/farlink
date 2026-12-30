package store

import (
	"database/sql"
	"fmt"
	"os"
	"path/filepath"
	"strings"

	_ "modernc.org/sqlite"
)

// Store manages all persistent SQLite state for farlink-server.
type Store struct {
	db *sql.DB
}

// Open initializes a SQLite database at path (or ":memory:" for tests),
// configures WAL mode and foreign keys, and applies idempotent migrations.
func Open(path string) (*Store, error) {
	if path != ":memory:" && path != "" {
		dir := filepath.Dir(path)
		if dir != "" && dir != "." {
			if err := os.MkdirAll(dir, 0o700); err != nil {
				return nil, fmt.Errorf("mkdir db dir: %w", err)
			}
		}
	}
	db, err := sql.Open("sqlite", path)
	if err != nil {
		return nil, fmt.Errorf("open sqlite %s: %w", path, err)
	}
	// Single connection eliminates SQLITE_BUSY contention inside a single process
	// while keeping write transactions strictly serialized.
	db.SetMaxOpenConns(1)
	db.SetMaxIdleConns(1)

	pragmas := []string{
		"PRAGMA foreign_keys = ON;",
		"PRAGMA busy_timeout = 5000;",
	}
	if path != ":memory:" {
		pragmas = append(pragmas, "PRAGMA journal_mode = WAL;", "PRAGMA synchronous = NORMAL;")
	}
	for _, p := range pragmas {
		if _, err := db.Exec(p); err != nil {
			_ = db.Close()
			return nil, fmt.Errorf("exec pragma %q: %w", p, err)
		}
	}

	s := &Store{db: db}
	if err := s.migrate(); err != nil {
		_ = db.Close()
		return nil, err
	}
	return s, nil
}

func (s *Store) Close() error {
	if s == nil || s.db == nil {
		return nil
	}
	return s.db.Close()
}

func (s *Store) migrate() error {
	const schema = `
CREATE TABLE IF NOT EXISTS signal_devices (
	device_id TEXT PRIMARY KEY,
	password_hash TEXT NOT NULL,
	public_key TEXT UNIQUE,
	platform TEXT NOT NULL DEFAULT '',
	version TEXT NOT NULL DEFAULT '',
	last_seen INTEGER NOT NULL,
	created_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS reconnect_tokens (
	token_hash TEXT PRIMARY KEY,
	device_id TEXT NOT NULL REFERENCES signal_devices(device_id) ON DELETE CASCADE,
	expires_at INTEGER NOT NULL,
	created_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_reconnect_tokens_device ON reconnect_tokens(device_id);

CREATE TABLE IF NOT EXISTS users (
	id INTEGER PRIMARY KEY AUTOINCREMENT,
	username TEXT NOT NULL UNIQUE,
	password_hash TEXT NOT NULL,
	is_admin INTEGER NOT NULL DEFAULT 0,
	disabled INTEGER NOT NULL DEFAULT 0,
	totp_secret TEXT NOT NULL DEFAULT '',
	totp_enabled INTEGER NOT NULL DEFAULT 0,
	created_at INTEGER NOT NULL,
	updated_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS account_control_policy (
    user_id INTEGER PRIMARY KEY REFERENCES users(id) ON DELETE CASCADE,
    allow_multi_control INTEGER NOT NULL CHECK (allow_multi_control IN (0, 1)),
    revision INTEGER NOT NULL CHECK (revision > 0)
);

CREATE TABLE IF NOT EXISTS invites (
	code_hash TEXT PRIMARY KEY,
	code_prefix TEXT NOT NULL,
	created_by TEXT NOT NULL,
	max_uses INTEGER NOT NULL DEFAULT 1,
	used_count INTEGER NOT NULL DEFAULT 0,
	expires_at INTEGER NOT NULL,
	created_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS user_sessions (
	id INTEGER PRIMARY KEY AUTOINCREMENT,
	user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
	device_id TEXT NOT NULL,
	public_key TEXT NOT NULL,
	access_token_hash TEXT NOT NULL UNIQUE,
	refresh_token_hash TEXT NOT NULL UNIQUE,
	access_expires_at INTEGER NOT NULL,
	refresh_expires_at INTEGER NOT NULL,
	revoked INTEGER NOT NULL DEFAULT 0,
	created_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_user_sessions_user_device ON user_sessions(user_id, device_id);
CREATE INDEX IF NOT EXISTS idx_user_sessions_pubkey ON user_sessions(public_key);

CREATE TABLE IF NOT EXISTS account_devices (
	user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
	device_id TEXT NOT NULL,
	public_key TEXT NOT NULL UNIQUE,
	fingerprint TEXT NOT NULL,
	host_name TEXT NOT NULL DEFAULT '',
	wake_mac TEXT NOT NULL DEFAULT '',
	quick_launch_json TEXT NOT NULL DEFAULT '',
	device_info_json TEXT NOT NULL DEFAULT '',
	alias TEXT NOT NULL DEFAULT '',
	groups_json TEXT NOT NULL DEFAULT '[]',
	platform TEXT NOT NULL DEFAULT '',
	auto_trust_enabled INTEGER NOT NULL DEFAULT 1,
	last_seen INTEGER NOT NULL,
	created_at INTEGER NOT NULL,
	updated_at INTEGER NOT NULL,
	PRIMARY KEY (user_id, device_id)
);
CREATE INDEX IF NOT EXISTS idx_account_devices_user ON account_devices(user_id);

CREATE TABLE IF NOT EXISTS account_groups (
	id INTEGER PRIMARY KEY AUTOINCREMENT,
	user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
	name TEXT NOT NULL,
	sort_order INTEGER NOT NULL DEFAULT 0,
	created_at INTEGER NOT NULL,
	updated_at INTEGER NOT NULL,
	UNIQUE (user_id, name)
);

CREATE TABLE IF NOT EXISTS router_bind_codes (
	user_id INTEGER PRIMARY KEY REFERENCES users(id) ON DELETE CASCADE,
	code_hash TEXT NOT NULL UNIQUE,
	expires_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS routers (
	id TEXT PRIMARY KEY,
	user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
	identity TEXT NOT NULL,
	token_hash TEXT NOT NULL UNIQUE,
	name TEXT NOT NULL DEFAULT '',
	lan_mac TEXT NOT NULL DEFAULT '',
	created_at INTEGER NOT NULL,
	updated_at INTEGER NOT NULL,
	last_seen INTEGER NOT NULL,
	UNIQUE (user_id, identity)
);

-- A router reserves one MAC. Only the matching account (or the local
-- server administrator) can approve the exact request. Deleting the device
-- invalidates approval without giving its MAC back to the primary account.
CREATE TABLE IF NOT EXISTS router_wake_assignments (
	router_id TEXT NOT NULL REFERENCES routers(id) ON DELETE CASCADE,
	mac TEXT NOT NULL,
	request_id TEXT NOT NULL UNIQUE,
	account TEXT NOT NULL,
	user_id INTEGER,
	device_id TEXT,
	public_key TEXT,
	PRIMARY KEY (router_id, mac),
	FOREIGN KEY (user_id, device_id) REFERENCES account_devices(user_id, device_id) ON DELETE SET NULL
);
CREATE INDEX IF NOT EXISTS idx_router_wake_user ON router_wake_assignments(user_id,device_id);

CREATE TABLE IF NOT EXISTS router_lan_hosts (
	router_id TEXT NOT NULL REFERENCES routers(id) ON DELETE CASCADE,
	mac TEXT NOT NULL,
	ip TEXT NOT NULL DEFAULT '',
	hostname TEXT NOT NULL DEFAULT '',
	last_seen INTEGER NOT NULL,
	PRIMARY KEY (router_id, mac)
);
`
	if _, err := s.db.Exec(schema); err != nil {
		return fmt.Errorf("migrate sqlite schema: %w", err)
	}
	var hasWakeMAC bool
	if err := s.db.QueryRow(`SELECT EXISTS(SELECT 1 FROM pragma_table_info('account_devices') WHERE name = 'wake_mac')`).Scan(&hasWakeMAC); err != nil {
		return fmt.Errorf("inspect account_devices: %w", err)
	}
	if !hasWakeMAC {
		if _, err := s.db.Exec(`ALTER TABLE account_devices ADD COLUMN wake_mac TEXT NOT NULL DEFAULT ''`); err != nil {
			return fmt.Errorf("migrate account_devices.wake_mac: %w", err)
		}
	}
	var hasQuickLaunchJSON bool
	if err := s.db.QueryRow(`SELECT EXISTS(SELECT 1 FROM pragma_table_info('account_devices') WHERE name = 'quick_launch_json')`).Scan(&hasQuickLaunchJSON); err != nil {
		return fmt.Errorf("inspect account_devices: %w", err)
	}
	if !hasQuickLaunchJSON {
		if _, err := s.db.Exec(`ALTER TABLE account_devices ADD COLUMN quick_launch_json TEXT NOT NULL DEFAULT ''`); err != nil &&
			!strings.Contains(strings.ToLower(err.Error()), "duplicate column") {
			return fmt.Errorf("migrate account_devices.quick_launch_json: %w", err)
		}
	}
	var hasDeviceInfoJSON bool
	if err := s.db.QueryRow(`SELECT EXISTS(SELECT 1 FROM pragma_table_info('account_devices') WHERE name = 'device_info_json')`).Scan(&hasDeviceInfoJSON); err != nil {
		return fmt.Errorf("inspect account_devices: %w", err)
	}
	if !hasDeviceInfoJSON {
		if _, err := s.db.Exec(`ALTER TABLE account_devices ADD COLUMN device_info_json TEXT NOT NULL DEFAULT ''`); err != nil &&
			!strings.Contains(strings.ToLower(err.Error()), "duplicate column") {
			return fmt.Errorf("migrate account_devices.device_info_json: %w", err)
		}
	}
	return nil
}
