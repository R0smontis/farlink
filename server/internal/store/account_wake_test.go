package store

import (
	"path/filepath"
	"testing"
	"time"
)

func TestAccountQuickLaunchJSONMigration(t *testing.T) {
	path := filepath.Join(t.TempDir(), "farlink-server.db")
	open := func() *Store {
		t.Helper()
		s, err := Open(path)
		if err != nil {
			t.Fatal(err)
		}
		return s
	}
	s := open()
	_, err := s.db.Exec(`ALTER TABLE account_devices DROP COLUMN quick_launch_json;
		INSERT INTO users (id, username, password_hash, created_at, updated_at) VALUES (1, 'bob', '', 1, 1);
		INSERT INTO signal_devices (device_id, public_key, password_hash, last_seen, created_at)
			VALUES ('123456789', 'key', '', 1, 1);
		INSERT INTO account_devices (user_id, device_id, public_key, fingerprint, host_name, alias, last_seen, created_at, updated_at)
			VALUES (1, '123456789', 'key', 'fp', 'Desktop', 'Office', 1, 1, 1);`)
	if err != nil {
		t.Fatal(err)
	}
	if err := s.Close(); err != nil {
		t.Fatal(err)
	}

	s = open()
	d, err := s.GetAccountDevice(1, "123456789")
	if err != nil || d.QuickLaunchJSON != "" || d.HostName != "Desktop" || d.Alias != "Office" {
		t.Fatalf("migrated binding: %+v, %v", d, err)
	}
	payload := `{"version":1,"items":[{"id":"a","title":"微信","command":"/Applications/WeChat.app"}]}`
	if _, err := s.UpdateAccountDevice(1, d.DeviceID, AccountDevicePatch{QuickLaunchJSON: &payload}, time.Now()); err != nil {
		t.Fatal(err)
	}
	if err := s.Close(); err != nil {
		t.Fatal(err)
	}
	s = open()
	defer s.Close()
	d, err = s.GetAccountDevice(1, "123456789")
	if err != nil || d.QuickLaunchJSON != payload {
		t.Fatalf("reopening must preserve quick launch data: %+v, %v", d, err)
	}
	// Re-login without the optional field preserves the stored list; a
	// supplied value replaces it, and a patch can clear it explicitly.
	if _, err := s.UpsertAccountDevice(AccountDevice{
		UserID: 1, DeviceID: "123456789", PublicKey: "key", Fingerprint: "fp",
		HostName: "Desktop", Alias: "Office", AutoTrustEnabled: true,
	}, time.Now()); err != nil {
		t.Fatal(err)
	}
	d, err = s.GetAccountDevice(1, "123456789")
	if err != nil || d.QuickLaunchJSON != payload {
		t.Fatalf("relogin erased quick launch data: %+v, %v", d, err)
	}
	const replacement = `{"version":1,"items":[]}`
	if _, err := s.UpsertAccountDevice(AccountDevice{
		UserID: 1, DeviceID: "123456789", PublicKey: "key", Fingerprint: "fp",
		HostName: "Desktop", Alias: "Office", QuickLaunchJSON: replacement,
		AutoTrustEnabled: true,
	}, time.Now()); err != nil {
		t.Fatal(err)
	}
	d, err = s.GetAccountDevice(1, "123456789")
	if err != nil || d.QuickLaunchJSON != replacement {
		t.Fatalf("relogin did not update quick launch data: %+v, %v", d, err)
	}
	empty := ""
	if _, err := s.UpdateAccountDevice(1, "123456789", AccountDevicePatch{QuickLaunchJSON: &empty}, time.Now()); err != nil {
		t.Fatal(err)
	}
	d, err = s.GetAccountDevice(1, "123456789")
	if err != nil || d.QuickLaunchJSON != "" {
		t.Fatalf("empty patch did not clear quick launch data: %+v, %v", d, err)
	}
}

func TestAccountWakeMACMigration(t *testing.T) {
	path := filepath.Join(t.TempDir(), "farlink-server.db")
	open := func() *Store {
		t.Helper()
		s, err := Open(path)
		if err != nil {
			t.Fatal(err)
		}
		return s
	}
	s := open()
	// Recreate a pre-upgrade binding on disk, including its signaling identity.
	_, err := s.db.Exec(`ALTER TABLE account_devices DROP COLUMN wake_mac;
		INSERT INTO users (id, username, password_hash, created_at, updated_at) VALUES (1, 'alice', '', 1, 1);
		INSERT INTO signal_devices (device_id, public_key, password_hash, last_seen, created_at)
			VALUES ('123456789', 'key', '', 1, 1);
		INSERT INTO account_devices (user_id, device_id, public_key, fingerprint, host_name, alias, last_seen, created_at, updated_at)
			VALUES (1, '123456789', 'key', 'fp', 'Desktop', 'Office', 1, 1, 1);`)
	if err != nil {
		t.Fatal(err)
	}
	if err := s.Close(); err != nil {
		t.Fatal(err)
	}

	s = open()
	d, err := s.GetAccountDevice(1, "123456789")
	if err != nil || d.WakeMAC != "" || d.HostName != "Desktop" || d.Alias != "Office" {
		t.Fatalf("migrated binding: %+v, %v", d, err)
	}
	mac := "A0-AD-9F-17-64-85"
	if _, err := s.UpdateAccountDevice(1, d.DeviceID, AccountDevicePatch{WakeMAC: &mac}, time.Now()); err != nil {
		t.Fatal(err)
	}
	if err := s.Close(); err != nil {
		t.Fatal(err)
	}
	s = open()
	defer s.Close()
	d, err = s.GetAccountDevice(1, "123456789")
	if err != nil || d.WakeMAC != "a0:ad:9f:17:64:85" || d.Alias != "Office" {
		t.Fatalf("reopening must preserve the migrated MAC: %+v, %v", d, err)
	}
}
