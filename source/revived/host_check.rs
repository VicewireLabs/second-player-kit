//! One status request to the local two-player host. Does not join or list players.
use std::env;
use std::io::{self, Read};
use std::net::{Ipv4Addr, UdpSocket};
use std::process::ExitCode;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

const VERSION: [u16; 3] = [0, 1, 173];
type Check<T> = Result<T, &'static str>;

#[derive(Debug, PartialEq)]
struct Status {
    players: u8,
    limit: u8,
    uptime: u32,
    version: [u16; 3],
    local: bool,
    password: bool,
    pvp: u8,
}

fn bytes<const N: usize>(packet: &mut &[u8]) -> Check<[u8; N]> {
    let mut value = [0; N];
    packet.read_exact(&mut value).map_err(|_| "short reply")?;
    Ok(value)
}

fn byte(packet: &mut &[u8]) -> Check<u8> {
    Ok(bytes::<1>(packet)?[0])
}

fn text<'a>(packet: &mut &'a [u8]) -> Check<&'a str> {
    let length = usize::from(byte(packet)?);
    let raw = packet.get(..length).ok_or("short string")?;
    *packet = &packet[length..];
    std::str::from_utf8(raw).map_err(|_| "invalid text")
}

fn status(mut packet: &[u8], nonce: [u8; 4]) -> Check<Status> {
    if bytes::<4>(&mut packet)? != *b"RVI1" || bytes::<4>(&mut packet)? != nonce {
        return Err("unexpected status reply");
    }
    if text(&mut packet)? != "vicewire" {
        return Err("a different server is listening");
    }
    text(&mut packet)?; // description
    let tags = byte(&mut packet)?;
    if tags > 5 {
        return Err("invalid tag count");
    }
    for _ in 0..tags {
        text(&mut packet)?;
    }
    let players = byte(&mut packet)?;
    let limit = byte(&mut packet)?;
    if limit == 0 || players > limit {
        return Err("invalid player counts");
    }
    let uptime = u32::from_le_bytes(bytes(&mut packet)?);
    let mut version = [0; 3];
    for part in &mut version {
        *part = u16::from_le_bytes(bytes(&mut packet)?);
    }
    let [lobby, password, pvp, ambient, listed] = bytes(&mut packet)?;
    if lobby > 2 || password > 1 || pvp > 3 || ambient > 1 || listed > players.min(32) {
        return Err("invalid lobby details");
    }
    for _ in 0..listed {
        text(&mut packet)?;
    }
    // Later builds append fields. All known player names and tags stay private.
    Ok(Status {
        players,
        limit,
        uptime,
        version,
        local: lobby == 0,
        password: password == 1,
        pvp,
    })
}

impl Status {
    fn check(&self) -> Check<()> {
        if self.version != VERSION {
            return Err("expected the pinned 0.1.173 server");
        }
        if !self.local || self.password || self.pvp != 0 || self.limit != 2 {
            return Err("unexpected settings for the local two-player lobby");
        }
        Ok(())
    }
}

fn request(socket: &UdpSocket, nonce: [u8; 4]) -> io::Result<Vec<u8>> {
    let mut query = *b"RVQ1....";
    query[4..].copy_from_slice(&nonce);
    socket.set_read_timeout(Some(Duration::from_secs(2)))?;
    socket.send(&query)?;
    let mut reply = vec![0; 65535];
    let len = socket.recv(&mut reply)?;
    reply.truncate(len);
    Ok(reply)
}

fn run() -> Check<()> {
    if env::args_os().len() != 1 {
        return Err("no arguments accepted, the host is fixed at 127.0.0.1:7777");
    }
    let socket = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).map_err(|_| "cannot bind loopback")?;
    socket
        .connect((Ipv4Addr::LOCALHOST, 7777))
        .map_err(|_| "cannot select the local host")?;
    // Correlate one response to one request. This is not authentication.
    let nonce = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .subsec_nanos()
        .to_le_bytes();
    let reply = request(&socket, nonce).map_err(|_| "no status response from 127.0.0.1:7777")?;
    let info = status(&reply, nonce)?;
    let [major, phase, build] = info.version;
    println!(
        "vicewire {major}.{phase}.{build} | {}/{} connected | uptime {}s | local {} | pvp {} | password {}",
        info.players, info.limit, info.uptime, info.local, info.pvp, info.password
    );
    info.check()
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("host check failed: {error}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const ID: [u8; 4] = [1, 2, 3, 4];
    fn answer() -> Vec<u8> {
        let mut data = b"RVI1\x01\x02\x03\x04\x08vicewire\x00\x01\x03tag".to_vec();
        data.extend([1, 2, 9, 1, 0, 0, 0, 0, 1, 0, 173, 0, 0, 0, 0, 0, 1]);
        data.extend(b"\x04test");
        data
    }

    #[test]
    fn accepts_extra_fields_without_exposing_names() {
        let mut reply = answer();
        reply.extend(b"extension");
        let info = status(&reply, ID).unwrap();
        assert_eq!((info.players, info.limit, info.uptime), (1, 2, 265));
        assert_eq!(info.check(), Ok(()));
        assert!(!format!("{info:?}").contains("test"));
    }

    #[test]
    fn rejects_short_wrong_or_stale_replies() {
        let mut reply = answer();
        for end in 0..reply.len() {
            assert!(status(&reply[..end], ID).is_err());
        }
        assert!(status(&reply, [0; 4]).is_err());
        for i in [0, 9, 18, 23, 39, 41] {
            let old = reply[i];
            reply[i] = 255;
            assert!(status(&reply, ID).is_err());
            reply[i] = old;
        }
    }

    #[test]
    fn refuses_other_versions_and_configuration_drift() {
        for (index, value) in [(33, 91), (24, 3), (35, 2), (36, 1), (37, 1)] {
            let mut reply = answer();
            reply[index] = value;
            assert!(status(&reply, ID).unwrap().check().is_err());
        }
    }

    #[test]
    fn queries_once_over_loopback() {
        let server = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        server
            .set_read_timeout(Some(Duration::from_secs(2)))
            .unwrap();
        let client = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        client.connect(server.local_addr().unwrap()).unwrap();
        let responder = std::thread::spawn(move || {
            let mut data = [0; 16];
            let (n, peer) = server.recv_from(&mut data).unwrap();
            assert_eq!(&data[..n], b"RVQ1\x01\x02\x03\x04");
            server.send_to(&answer(), peer).unwrap();
        });
        let reply = request(&client, ID).unwrap();
        responder.join().unwrap();
        status(&reply, ID).unwrap().check().unwrap();
    }
}
