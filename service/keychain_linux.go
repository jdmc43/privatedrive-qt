package main

import (
	"errors"

	"github.com/zalando/go-keyring"
)

// The person's keyring (the Secret Service: GNOME Keyring, KWallet), over
// D-Bus in this process.
func keychainGet(service, account string) (string, bool, error) {
	value, err := keyring.Get(service, account)
	if errors.Is(err, keyring.ErrNotFound) {
		return "", false, nil
	}
	if err != nil {
		return "", false, err
	}
	return value, true, nil
}

func keychainSet(service, account, value string) error { return keyring.Set(service, account, value) }

func keychainDelete(service, account string) error {
	if err := keyring.Delete(service, account); err != nil && !errors.Is(err, keyring.ErrNotFound) {
		return err
	}
	return nil
}
