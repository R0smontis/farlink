package store

import (
	"database/sql"
	"errors"
	"net"
	"net/netip"
	"strings"
	"time"

	"github.com/R0smontis/farlink/server/internal/auth"
)

// A router credential authorizes only the router socket. It is never listed.
type Router struct {
	ID        string          `json:"router_id"`
	Identity  string          `json:"identity"`
	Name      string          `json:"name"`
	LANMAC    string          `json:"lan_mac"`
	CreatedAt int64           `json:"created_at"`
	UpdatedAt int64           `json:"updated_at"`
	LastSeen  int64           `json:"last_seen"`
	Online    bool            `json:"online"`
	LANHosts  []RouterLANHost `json:"lan_hosts"`
}

type RouterLANHost struct {
	MAC      string `json:"mac"`
	IP       string `json:"ip"`
	Hostname string `json:"hostname"`
	LastSeen int64  `json:"last_seen,omitempty"`
}

var ErrInvalidRouter = errors.New("invalid router identity, name or LAN MAC")

// RouterMAC accepts individual, nonzero EUI-48 addresses only.
func RouterMAC(value string) string {
	m, err := net.ParseMAC(strings.TrimSpace(value))
	if err != nil || len(m) != 6 || m[0]&1 != 0 || [6]byte(m) == [6]byte{} {
		return ""
	}
	return m.String()
}

func (s *Store) CreateRouterBindCode(userID int64, now time.Time) (string, int64, error) {
	code, err := auth.RandomHex(6)
	if err != nil {
		return "", 0, err
	}
	expires := now.Add(10 * time.Minute).Unix()
	_, err = s.db.Exec(`INSERT INTO router_bind_codes(user_id,code_hash,expires_at) VALUES(?,?,?)
		ON CONFLICT(user_id) DO UPDATE SET code_hash=excluded.code_hash,expires_at=excluded.expires_at`,
		userID, auth.HashToken(code), expires)
	return code, expires, err
}

// Pass an authenticated user ID for direct registration, or zero and a one-time
// pairing code. Code consumption and credential creation commit together.
func (s *Store) RegisterRouter(userID int64, code, identity, name, lanMAC string, now time.Time) (id, token string, err error) {
	identity, name = strings.TrimSpace(identity), strings.TrimSpace(name)
	if lanMAC != "" {
		lanMAC = RouterMAC(lanMAC)
		if lanMAC == "" {
			return "", "", ErrInvalidRouter
		}
	}
	if identity == "" || len(identity) > 128 || len(name) > 128 {
		return "", "", ErrInvalidRouter
	}
	if id, err = auth.RandomHex(16); err != nil {
		return "", "", err
	}
	if token, err = auth.RandomHex(32); err != nil {
		return "", "", err
	}
	tx, err := s.db.Begin()
	if err != nil {
		return "", "", err
	}
	defer tx.Rollback()
	if userID == 0 {
		code = strings.ToLower(strings.TrimSpace(code))
		err = tx.QueryRow(`DELETE FROM router_bind_codes WHERE code_hash=? AND expires_at>?
			AND user_id IN (SELECT id FROM users WHERE disabled=0) RETURNING user_id`,
			auth.HashToken(code), now.Unix()).Scan(&userID)
		if errors.Is(err, sql.ErrNoRows) {
			return "", "", ErrNotFound
		}
		if err != nil {
			return "", "", err
		}
	}
	err = tx.QueryRow(`INSERT INTO routers (id,user_id,identity,token_hash,name,lan_mac,created_at,updated_at,last_seen)
		VALUES (?,?,?,?,?,?,?,?,0)
		ON CONFLICT(user_id,identity) DO UPDATE SET token_hash=excluded.token_hash,name=excluded.name,
		lan_mac=excluded.lan_mac,updated_at=excluded.updated_at RETURNING id`,
		id, userID, identity, auth.HashToken(token), name, lanMAC, now.Unix(), now.Unix()).Scan(&id)
	if err != nil {
		return "", "", err
	}
	// Re-pairing must not carry third-party approvals to a new credential.
	if _, err = tx.Exec(`DELETE FROM router_wake_assignments WHERE router_id=?`, id); err != nil {
		return "", "", err
	}
	return id, token, tx.Commit()
}

func (s *Store) AuthenticateRouter(tokenHash string) (string, error) {
	var id string
	err := s.db.QueryRow(`SELECT r.id FROM routers r JOIN users u ON u.id=r.user_id
		WHERE r.token_hash=? AND u.disabled=0`, tokenHash).Scan(&id)
	if errors.Is(err, sql.ErrNoRows) {
		return "", ErrNotFound
	}
	return id, err
}

func (s *Store) ListRouters(userID int64) ([]Router, error) {
	rows, err := s.db.Query(`SELECT r.id,r.identity,r.name,r.lan_mac,r.created_at,r.updated_at,r.last_seen,
		COALESCE(h.mac,''),COALESCE(h.ip,''),COALESCE(h.hostname,''),COALESCE(h.last_seen,0)
		FROM routers r LEFT JOIN router_lan_hosts h ON h.router_id=r.id WHERE r.user_id=?
		ORDER BY r.created_at,r.id,h.hostname,h.ip,h.mac`, userID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	routers := make([]Router, 0)
	for rows.Next() {
		var r Router
		var host RouterLANHost
		if err := rows.Scan(&r.ID, &r.Identity, &r.Name, &r.LANMAC, &r.CreatedAt, &r.UpdatedAt, &r.LastSeen,
			&host.MAC, &host.IP, &host.Hostname, &host.LastSeen); err != nil {
			return nil, err
		}
		if len(routers) == 0 || routers[len(routers)-1].ID != r.ID {
			r.LANHosts = []RouterLANHost{}
			routers = append(routers, r)
		}
		if host.MAC != "" {
			last := &routers[len(routers)-1]
			last.LANHosts = append(last.LANHosts, host)
		}
	}
	return routers, rows.Err()
}

// RouterIDs includes usable per-device routes for presence only. Router
// management and LAN discovery stay restricted to the pairing account.
func (s *Store) RouterIDs(userID int64) ([]string, error) {
	rows, err := s.db.Query(`SELECT id FROM routers WHERE user_id = ?
		UNION SELECT a.router_id`+activeWakeAssignments+` WHERE a.user_id=?`, userID, userID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var ids []string
	for rows.Next() {
		var id string
		if err := rows.Scan(&id); err != nil {
			return nil, err
		}
		ids = append(ids, id)
	}
	return ids, rows.Err()
}

func lanHostKey(name string) string {
	name = strings.ToLower(strings.TrimSuffix(strings.TrimSpace(name), "."))
	name = strings.TrimSuffix(strings.TrimSuffix(name, ".local"), ".lan")
	return accountHostName(name)
}

// EnrichWakeMACs uses current account-owned snapshots only. An inferred MAC is
// never persisted: a DHCP name may move to another machine, or be ambiguous.
func (s *Store) EnrichWakeMACs(userID int64, devices []AccountDevice) error {
	wanted := make(map[string]string)
	for i := range devices {
		d := &devices[i]
		if d.WakeMAC == "" {
			wanted[lanHostKey(d.HostName)] = ""
			wanted[lanHostKey(d.Alias)] = ""
		}
	}
	delete(wanted, "")
	if len(wanted) == 0 {
		return nil
	}
	rows, err := s.db.Query(`SELECT h.hostname, h.mac FROM routers r
		JOIN router_lan_hosts h ON h.router_id = r.id WHERE r.user_id = ? AND h.hostname != ''`, userID)
	if err != nil {
		return err
	}
	defer rows.Close()
	for rows.Next() {
		var name, mac string
		if err := rows.Scan(&name, &mac); err != nil {
			return err
		}
		key := lanHostKey(name)
		if previous, ok := wanted[key]; ok {
			if previous != "" && previous != mac {
				delete(wanted, key)
			} else {
				wanted[key] = mac
			}
		}
	}
	if err := rows.Err(); err != nil {
		return err
	}
	for i := range devices {
		d := &devices[i]
		if d.WakeMAC != "" {
			continue
		}
		d.WakeMAC = wanted[lanHostKey(d.HostName)]
		if d.WakeMAC == "" {
			d.WakeMAC = wanted[lanHostKey(d.Alias)]
		}
		d.WakeMACInferred = d.WakeMAC != ""
	}
	return nil
}

type WakeCandidate struct {
	Name         string
	Known        bool
	AssignmentID string
}

// WakeCandidates checks ownership even for explicit requests. The MAC index lookup
// avoids loading all neighbor snapshots for each wake.
func (s *Store) WakeCandidates(userID int64, routerID, mac string) (map[string]WakeCandidate, error) {
	return s.WakeCandidatesForDevice(userID, routerID, mac, "")
}

// A reserved MAC is excluded even from the owner's unknown-host fallback.
// A scoped route cannot be used to look up or manage a different router.
func (s *Store) WakeCandidatesForDevice(userID int64, routerID, mac, deviceID string) (map[string]WakeCandidate, error) {
	rows, err := s.db.Query(`SELECT r.id, r.name, h.mac IS NOT NULL, '' FROM routers r
		LEFT JOIN router_lan_hosts h ON h.router_id=r.id AND h.mac=?1
		WHERE r.user_id=?2 AND (?3='' OR r.id=?3)
			AND NOT EXISTS (SELECT 1 FROM router_wake_assignments a WHERE a.router_id=r.id AND a.mac=?1)
		UNION ALL SELECT a.router_id, '', 1, a.request_id`+activeWakeAssignments+`
		WHERE a.mac=?1 AND a.user_id=?2 AND ?3='' AND (?4='' OR a.device_id=?4)`,
		mac, userID, routerID, deviceID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make(map[string]WakeCandidate)
	for rows.Next() {
		var id string
		var candidate WakeCandidate
		if err := rows.Scan(&id, &candidate.Name, &candidate.Known, &candidate.AssignmentID); err != nil {
			return nil, err
		}
		out[id] = candidate
	}
	return out, rows.Err()
}

// SyncRouterLANHosts replaces a complete snapshot. Check the credential again in
// the transaction so a superseded socket cannot write after rotation or deletion.
func (s *Store) SyncRouterLANHosts(routerID, tokenHash string, hosts []RouterLANHost, now time.Time) error {
	_, err := s.SyncRouterReport(routerID, tokenHash, hosts, nil, now)
	return err
}

func (s *Store) SyncRouterReport(routerID, tokenHash string, hosts []RouterLANHost, assignments []WakeAssignment, now time.Time) ([]string, error) {
	if hosts == nil || len(hosts) > 4096 {
		return nil, ErrInvalidRouter
	}
	for i := range hosts {
		host := &hosts[i]
		host.MAC = RouterMAC(host.MAC)
		ip, err := netip.ParseAddr(host.IP)
		if host.MAC == "" || err != nil || !ip.Is4() || !ip.IsGlobalUnicast() || len(host.Hostname) > 255 {
			return nil, ErrInvalidRouter
		}
	}
	tx, err := s.db.Begin()
	if err != nil {
		return nil, err
	}
	defer tx.Rollback()
	ts := now.Unix()
	res, err := tx.Exec(`UPDATE routers SET last_seen=? WHERE id=? AND token_hash=?
		AND user_id IN (SELECT id FROM users WHERE disabled=0)`, ts, routerID, tokenHash)
	if err != nil {
		return nil, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return nil, ErrNotFound
	}
	if _, err := tx.Exec(`DELETE FROM router_lan_hosts WHERE router_id=?`, routerID); err != nil {
		return nil, err
	}
	stmt, err := tx.Prepare(`INSERT INTO router_lan_hosts(router_id,mac,ip,hostname,last_seen) VALUES(?,?,?,?,?)`)
	if err != nil {
		return nil, err
	}
	defer stmt.Close()
	for _, host := range hosts {
		if _, err := stmt.Exec(routerID, host.MAC, host.IP, host.Hostname, ts); err != nil {
			return nil, err
		}
	}
	active, err := syncWakeAssignments(tx, routerID, hosts, assignments)
	if err != nil {
		return nil, err
	}
	return active, tx.Commit()
}

func (s *Store) DeleteRouter(userID int64, routerID string) error {
	res, err := s.db.Exec(`DELETE FROM routers WHERE user_id=? AND id=?`, userID, routerID)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}
