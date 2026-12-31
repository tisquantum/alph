# Alph's relay

Two players online do not connect to each other: both talk to this relay, which hands the packets of one to the other. So nobody opens a port, and neither player learns the other's address. It also keeps the list behind "Find a game". The one Alph uses is `piks3.fly.dev`, UDP port 35101.

`alph_relay.py` needs Python 3 and nothing else. It keeps everything in memory, writes no file, and logs only how many games, players and packets there are.

## Running your own

Players who want to meet there both put its address into `alph.ini`:

```ini
relay = relay.example.org
```

By hand, on a machine with a public address whose firewall lets UDP port 35101 in:

```sh
python3 alph_relay.py
```

As a service on Linux with systemd:

```sh
sudo install -D alph_relay.py /opt/alph/alph_relay.py
sudo install -m 644 alph-relay.service /etc/systemd/system/
sudo systemctl enable --now alph-relay
```

With Docker:

```sh
docker build -t alph-relay . && docker run -d --restart always -p 35101:35101/udp alph-relay
```

On fly.io, with a name of your own as `app` in `fly.toml`:

```sh
fly apps create <name>
fly ips allocate-v4        # UDP needs a dedicated address, which costs $2 a month
fly deploy --ha=false      # one machine: the two players of a game have to meet in the same process
```

A new deployment ends no game: the players' copies ask for their places again within a second, and play goes on.

## Limits

A game takes about 200 packets and 25 KB a second in and as much out. The limits are at the top of `alph_relay.py`: 1,000 games, 16 players from one address, 20 wrong codes a minute from one address, and a rate for each game. An address gets nothing but a short answer until it has shown that it is the sender's own, so the relay cannot be used to flood somebody else.

The relay reads names on the list, and keeps only letters, digits, spaces and `.-_` of them. It does not read the packets of a game, which are not encrypted: they hold what the players press and, at the start, a copy of the host's save.

`python tests/a32/relay.py` checks it.
