# Foreground Booster

This program logs warnings and errors by default.

To enable informational logging for the `kf5.kcgroups` logging category, set `QT_LOGGING_RULES`:

```bash
QT_LOGGING_RULES="kf5.kcgroups.info=true" foreground_booster
```

If you run it through the systemd user service, set the same environment variable before starting the service:

```bash
systemctl --user set-environment QT_LOGGING_RULES="kf5.kcgroups.info=true"
systemctl --user restart plasma-foreground-booster.service
```

To disable the extra info logging again, unset the variable:

```bash
systemctl --user unset-environment QT_LOGGING_RULES
```
