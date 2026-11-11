# local/ — never committed

Everything in this directory except this README is gitignored. See RULE 0 in `CLAUDE.md`:
anything that came from the real installation lives here and nowhere else.

Create `local/site.md` with whatever the work needs:

```markdown
# site notes (LOCAL ONLY)

## Board
hostname / IP          : ...
DHCP reservation MAC   : ...
where it is mounted    : ...

## Casambi network
Bluetooth address      : ...            # also in include/secrets.h
password               : (in include/secrets.h)
units and their ids    : ...

## MQTT
broker host / port     : ...
username               : ...            # password in include/secrets.h
```

Never copy the board's network document (keys) here or anywhere else; it stays on the board.
