package store

import (
	"database/sql"
	"errors"
	"strings"

	"github.com/R0smontis/farlink/server/internal/auth"
)

// WakeAssignment is a reservation, not an authorization. The router chooses
// a fresh request ID whenever an administrator changes the target account.
type WakeAssignment struct {
	MAC       string `json:"mac"`
	Account   string `json:"account"`
	RequestID string `json:"request_id"`
}

// All presence, acknowledgment and dispatch queries check the same live device
// binding. An inferred MAC or a transplanted public key cannot grant access.
const activeWakeAssignments = ` FROM router_wake_assignments a
	JOIN routers r ON r.id=a.router_id
	JOIN users owner ON owner.id=r.user_id AND owner.disabled=0
	JOIN users u ON u.id=a.user_id AND u.username=a.account AND u.disabled=0 AND u.id<>r.user_id
	JOIN account_devices d ON d.user_id=a.user_id AND d.device_id=a.device_id
		AND d.public_key=a.public_key AND d.wake_mac=a.mac
	JOIN signal_devices sd ON sd.device_id=d.device_id AND sd.public_key=d.public_key `

// This runs in the snapshot transaction, including when the last assignment is
// removed. Never infer a grant from a user-supplied hostname or MAC alone.
func syncWakeAssignments(tx *sql.Tx, routerID string, hosts []RouterLANHost, assignments []WakeAssignment) ([]string, error) {
	if len(assignments) > 128 {
		return nil, ErrInvalidRouter
	}
	seen := make(map[string]bool, len(hosts)+len(assignments))
	for _, h := range hosts {
		seen[h.MAC] = true
	}
	keep := []any{routerID}
	for _, a := range assignments {
		mac, username := RouterMAC(a.MAC), NormalizeUsername(a.Account)
		if mac == "" || seen[mac] || !auth.IsLowerHex(a.RequestID, 16) || len(username) < 3 || len(username) > 64 ||
			strings.ContainsAny(username, "\x00\r\n\t") {
			return nil, ErrInvalidRouter
		}
		seen[mac] = true
		// A rebind to another user or with a different request ID is a
		// new reservation. Unchanged rows retain their pinned approval.
		if _, err := tx.Exec(`INSERT INTO router_wake_assignments(router_id,mac,request_id,account) VALUES(?,?,?,?)
			ON CONFLICT(router_id,mac) DO UPDATE SET request_id=excluded.request_id,account=excluded.account,
				user_id=NULL,device_id=NULL,public_key=NULL
			WHERE request_id<>excluded.request_id OR account<>excluded.account`,
			routerID, mac, a.RequestID, username); err != nil {
			return nil, err
		}
		keep = append(keep, mac)
	}
	del := `DELETE FROM router_wake_assignments WHERE router_id=?`
	if len(assignments) > 0 {
		del += ` AND mac NOT IN (?` + strings.Repeat(",?", len(assignments)-1) + ")"
	}
	if _, err := tx.Exec(del, keep...); err != nil {
		return nil, err
	}
	active := make([]string, 0, len(assignments))
	if len(assignments) == 0 {
		return active, nil
	}
	rows, err := tx.Query(`SELECT a.request_id`+activeWakeAssignments+` WHERE a.router_id=?`, routerID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	for rows.Next() {
		var id string
		if err := rows.Scan(&id); err != nil {
			return nil, err
		}
		active = append(active, id)
	}
	return active, rows.Err()
}

// SetWakeApproval is called only for an authenticated account (or by the local
// server administrator). No API accepts a username from a different account.
// The observed grant cannot be retargeted by a later snapshot.
func (s *Store) SetWakeApproval(userID int64, deviceID, mac, requestID string, approve bool) error {
	mac = RouterMAC(mac)
	if mac == "" || !auth.IsLowerHex(requestID, 16) || deviceID == "" || userID <= 0 {
		return ErrNotFound
	}
	var res sql.Result
	var err error
	if approve {
		res, err = s.db.Exec(`UPDATE router_wake_assignments AS a SET (user_id,device_id,public_key) =
			(SELECT d.user_id,d.device_id,d.public_key FROM account_devices d
				WHERE d.user_id=?1 AND d.device_id=?2)
			WHERE a.request_id=?3 AND a.mac=?4
			AND EXISTS (SELECT 1 FROM users u
				JOIN account_devices d ON d.user_id=u.id
				JOIN signal_devices sd ON sd.device_id=d.device_id AND sd.public_key=d.public_key
				JOIN routers r ON r.id=a.router_id
				JOIN users owner ON owner.id=r.user_id AND owner.disabled=0
				WHERE u.id=?1 AND u.username=a.account AND u.disabled=0 AND u.id<>r.user_id
					AND d.device_id=?2 AND d.wake_mac=a.mac AND d.public_key<>'')`,
			userID, deviceID, requestID, mac)
	} else {
		res, err = s.db.Exec(`UPDATE router_wake_assignments SET user_id=NULL,device_id=NULL,public_key=NULL
			WHERE user_id=? AND device_id=? AND request_id=? AND mac=?`, userID, deviceID, requestID, mac)
	}
	if err != nil {
		return err
	}
	if n, err := res.RowsAffected(); err != nil {
		return err
	} else if n != 1 {
		return ErrNotFound
	}
	return nil
}

// ResolveWakeTarget is for local operator commands. Require exactly one
// verified device on that account and a matching request from the router.
func (s *Store) ResolveWakeTarget(account, mac, requestID string) (int64, string, error) {
	var userID int64
	var deviceID string
	err := s.db.QueryRow(`SELECT u.id,d.device_id FROM users u
		JOIN account_devices d ON d.user_id=u.id
		JOIN signal_devices sd ON sd.device_id=d.device_id AND sd.public_key=d.public_key
		JOIN router_wake_assignments a ON a.mac=d.wake_mac AND a.account=u.username
		WHERE u.username=? AND u.disabled=0 AND d.wake_mac=? AND a.request_id=?
		GROUP BY u.id HAVING COUNT(*)=1`, NormalizeUsername(account), RouterMAC(mac), requestID).Scan(&userID, &deviceID)
	if errors.Is(err, sql.ErrNoRows) {
		err = ErrNotFound
	}
	return userID, deviceID, err
}
