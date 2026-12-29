package store

import (
	"database/sql"
	"errors"
)

// Revision zero preserves the pre-policy behavior of existing installations.
// The policy is per account, not per device or transport.
type ControlPolicy struct {
	AllowMultiControl bool  `json:"allow_multi_control"`
	Revision          int64 `json:"revision"`
}

func (s *Store) ControlPolicy(userID int64) (ControlPolicy, error) {
	var result ControlPolicy
	err := s.db.QueryRow("SELECT allow_multi_control, revision FROM account_control_policy WHERE user_id=?", userID).Scan(&result.AllowMultiControl, &result.Revision)
	if errors.Is(err, sql.ErrNoRows) {
		return ControlPolicy{AllowMultiControl: true}, nil
	}
	return result, err
}

// The first write and future edits both compare the revision atomically.
// A stale settings page must not undo a change made by another device.
func (s *Store) SetControlPolicy(userID int64, enabled bool, revision int64) (ControlPolicy, bool, error) {
	var result sql.Result
	var err error
	if revision == 0 {
		result, err = s.db.Exec("INSERT INTO account_control_policy(user_id,allow_multi_control,revision) VALUES(?,?,1) ON CONFLICT(user_id) DO NOTHING", userID, enabled)
	} else {
		result, err = s.db.Exec("UPDATE account_control_policy SET allow_multi_control=?,revision=revision+1 WHERE user_id=? AND revision=?", enabled, userID, revision)
	}
	if err != nil {
		return ControlPolicy{}, false, err
	}
	n, err := result.RowsAffected()
	if err != nil || n != 1 {
		return ControlPolicy{}, false, err
	}
	return ControlPolicy{AllowMultiControl: enabled, Revision: revision + 1}, true, nil
}
