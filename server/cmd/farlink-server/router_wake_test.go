package main

import (
	"bytes"
	"database/sql"
	"path/filepath"
	"strings"
	"testing"

	"github.com/R0smontis/farlink/server/internal/store"
)

func TestRouterWakeOperatorCommand(t *testing.T) {
	path := filepath.Join(t.TempDir(), "wake.db")
	st, err := store.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	st.Close()
	db, err := sql.Open("sqlite", path)
	if err != nil {
		t.Fatal(err)
	}
	const id = "0123456789abcdef0123456789abcdef"
	const mac = "02:ab:cd:ef:00:11"
	_, err = db.Exec(`INSERT INTO users (id,username,password_hash,created_at,updated_at) VALUES (1,'primary','',1,1),(2,'guest','',1,1);
		INSERT INTO routers(id,user_id,identity,token_hash,created_at,updated_at,last_seen) VALUES('r',1,'test','dummy',1,1,1);
		INSERT INTO signal_devices(device_id,public_key,password_hash,last_seen,created_at) VALUES('pc','key','',1,1);
		INSERT INTO account_devices(user_id,device_id,public_key,fingerprint,wake_mac,last_seen,created_at,updated_at)
			VALUES(2,'pc','key','fp','02:ab:cd:ef:00:11',1,1,1);
		INSERT INTO router_wake_assignments(router_id,mac,request_id,account) VALUES('r','02:ab:cd:ef:00:11','0123456789abcdef0123456789abcdef','guest')`)
	if err != nil {
		t.Fatal(err)
	}
	db.Close()
	for _, tc := range []struct {
		action, account string
		success, active bool
	}{
		{"check", "guest", false, false},
		{"approve", "primary", false, false},
		{"approve", "guest", true, true},
		{"check", "guest", true, true},
		{"revoke", "guest", true, false},
		{"check", "guest", false, false},
	} {
		var out bytes.Buffer
		err := runRouterWake([]string{tc.action, "--db", path, "--account", tc.account, "--request", id, "--mac", mac}, &out)
		if (err == nil) != tc.success || strings.Contains(out.String(), "authorized=true") != tc.active ||
			(tc.success && !strings.Contains(out.String(), "packets_sent=0")) {
			t.Fatalf("%+v: %v %q", tc, err, out.String())
		}
	}
}
