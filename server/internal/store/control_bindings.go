package store

type ControlBinding struct {
	Key     string
	Trusted bool
}

// Read only the identity bindings. Wallpapers, quick launch data and other
// account settings do not belong in the live viewer channel.
func (s *Store) ControlBindings(userID int64) (map[string]ControlBinding, error) {
	rows, err := s.db.Query(`SELECT a.device_id, a.public_key, a.auto_trust_enabled
  FROM account_devices a JOIN signal_devices d USING(device_id, public_key)
  WHERE a.user_id = ?`, userID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	result := make(map[string]ControlBinding)
	for rows.Next() {
		var id string
		var b ControlBinding
		if err := rows.Scan(&id, &b.Key, &b.Trusted); err != nil {
			return nil, err
		}
		result[id] = b
	}
	return result, rows.Err()
}
