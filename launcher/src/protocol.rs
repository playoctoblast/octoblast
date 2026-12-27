use serde::{Deserialize, Serialize};

pub const DEFAULT_LOBBY_PORT: u16 = 26700;
pub const BASE_GAME_UDP_PORT: u16 = 26710;
pub const DISCOVERY_MAGIC: &str = "BLT2_DISCOVER_V1";

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LobbyPlayer {
    pub slot: u8,
    pub name: String,
    pub ip: String,
    pub game_udp_port: u16,
    pub ready: bool,
    pub is_host: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RoomSummary {
    pub room_id: String,
    pub room_name: String,
    pub host_name: String,
    pub player_count: usize,
    pub max_players: usize,
    pub in_game: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RoomDetail {
    pub room_id: String,
    pub room_name: String,
    pub max_players: usize,
    pub in_game: bool,
    pub players: Vec<LobbyPlayer>,
    pub chat: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LaunchInstruction {
    pub room_id: String,
    pub assigned_slot: u8,
    pub player_name: String,
    pub host_ip: String,
    pub host_udp_port: u16,
    pub peers_csv: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub enum ClientRequest {
    ListRooms,
    CreateRoom {
        room_name: String,
        player_name: String,
        client_ip_override: Option<String>,
    },
    JoinRoom {
        room_id: String,
        player_name: String,
        client_ip_override: Option<String>,
    },
    PollRoom {
        room_id: String,
        slot: u8,
    },
    SetReady {
        room_id: String,
        slot: u8,
        ready: bool,
    },
    SendChat {
        room_id: String,
        slot: u8,
        message: String,
    },
    StartGame {
        room_id: String,
        slot: u8,
    },
    LeaveRoom {
        room_id: String,
        slot: u8,
    },
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub enum ServerResponse {
    RoomList {
        rooms: Vec<RoomSummary>,
    },
    JoinedRoom {
        assigned_slot: u8,
        room: RoomDetail,
    },
    RoomState {
        room: RoomDetail,
        launch: Option<LaunchInstruction>,
    },
    LeftRoom,
    Error {
        message: String,
    },
}
