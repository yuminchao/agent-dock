use agent_dock_history::protocol::{MAX_REQUEST_BYTES, Method, decode_request, read_request_line};
use std::io::{BufReader, Cursor};

#[test]
fn validates_envelope_and_correlates_parameter_errors() {
    let request = decode_request(br#"{"request_id":"a","method":"status","params":{}}"#).unwrap();
    assert_eq!(request.request_id, "a");
    assert!(matches!(request.method, Method::Status(_)));
    for input in [
        r#"{"request_id":"b","method":"status","params":{"actor":"admin"}}"#,
        r#"{"request_id":"b","method":"execute_sql","params":{}}"#,
        r#"{"request_id":"b","method":"set_recording","params":{"enabled":"false"}}"#,
        r#"{"request_id":"b","method":"context","params":{"message_row_id":1,"before":51,"after":0}}"#,
        r#"{"request_id":"b","method":"search","params":{"query":"x","offset":0,"limit":0}}"#,
    ] {
        let error = decode_request(input.as_bytes()).unwrap_err();
        assert_eq!(error.request_id.as_deref(), Some("b"));
        let wire = serde_json::to_value(error).unwrap();
        assert_eq!(wire["error"]["code"], "InvalidParams");
        assert!(wire.get("result").is_none());
    }
    assert!(decode_request(b"{").unwrap_err().request_id.is_none());
}

#[test]
fn drains_oversize_line_and_recovers_without_losing_next_request() {
    let mut bytes = vec![b'x'; MAX_REQUEST_BYTES + 5];
    bytes.extend_from_slice(b"\n{\"request_id\":\"next\",\"method\":\"status\",\"params\":{}}\n");
    let mut reader = BufReader::with_capacity(7, Cursor::new(bytes));
    assert!(read_request_line(&mut reader).unwrap().unwrap().is_err());
    let line = read_request_line(&mut reader).unwrap().unwrap().unwrap();
    assert_eq!(decode_request(&line).unwrap().request_id, "next");
    assert!(read_request_line(&mut reader).unwrap().is_none());
}

#[test]
fn byte_limit_utf8_crlf_and_eof_are_explicit() {
    let mut reader = Cursor::new(vec![b' '; MAX_REQUEST_BYTES]);
    assert_eq!(
        read_request_line(&mut reader)
            .unwrap()
            .unwrap()
            .unwrap()
            .len(),
        MAX_REQUEST_BYTES
    );
    let mut reader = Cursor::new("好".repeat(MAX_REQUEST_BYTES / 3 + 1).into_bytes());
    assert!(read_request_line(&mut reader).unwrap().unwrap().is_err());
    let mut reader = BufReader::with_capacity(1, Cursor::new(b"{}\r\n\n{}"));
    assert_eq!(
        read_request_line(&mut reader).unwrap().unwrap().unwrap(),
        b"{}"
    );
    assert!(decode_request(&read_request_line(&mut reader).unwrap().unwrap().unwrap()).is_err());
    assert_eq!(
        read_request_line(&mut reader).unwrap().unwrap().unwrap(),
        b"{}"
    );
    assert!(decode_request(&[0xff]).is_err());
}

#[test]
fn every_whitelisted_method_has_strict_typed_parameters() {
    let cases = [
        (
            "register",
            serde_json::json!({"workspace_id":"w","workspace_name":"W","client_id":"c","agent_kind":"codex","session_id":"s","session_name":"S","native_session_id":"n"}),
        ),
        (
            "ingest",
            serde_json::json!({"event":{"event_id":"e","workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n","message_id":"m","role":"user","revision":0,"operation":"replace","text":"hi","content_blocks":[],"occurred_at_ms":0,"is_final":true,"quoted_or_pasted":false}}),
        ),
        ("messages", serde_json::json!({"session_id":"s"})),
        (
            "search",
            serde_json::json!({"query":"","offset":0,"limit":100}),
        ),
        (
            "context",
            serde_json::json!({"message_row_id":1,"before":50,"after":50}),
        ),
        ("delete_session", serde_json::json!({"session_id":"s"})),
        ("set_recording", serde_json::json!({"enabled":false})),
        ("status", serde_json::json!({})),
        ("list_sessions", serde_json::json!({})),
    ];
    for (method, params) in cases {
        let mut wire = serde_json::json!({"request_id":method,"method":method,"params":params});
        assert_eq!(
            decode_request(&serde_json::to_vec(&wire).unwrap())
                .unwrap()
                .request_id,
            method
        );
        wire["params"]["unexpected"] = true.into();
        assert!(decode_request(&serde_json::to_vec(&wire).unwrap()).is_err());
    }
    let nested = serde_json::json!({"request_id":"i","method":"ingest","params":{"event":{"event_id":"e","workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n","message_id":"m","role":"user","revision":0,"operation":"replace","text":"hi","content_blocks":[],"occurred_at_ms":0,"is_final":true,"quoted_or_pasted":false,"actor":"admin"}}});
    assert!(decode_request(&serde_json::to_vec(&nested).unwrap()).is_err());
}

#[test]
fn direct_decoder_enforces_byte_limit_and_does_not_echo_input() {
    let wire = serde_json::json!({"request_id":"id","method":"search","params":{"query":"界".repeat(257),"offset":0,"limit":1}});
    let error = decode_request(&serde_json::to_vec(&wire).unwrap()).unwrap_err();
    assert!(!serde_json::to_string(&error).unwrap().contains('界'));
    assert!(decode_request(&vec![b' '; MAX_REQUEST_BYTES + 1]).is_err());
    let mut line = vec![b' '; MAX_REQUEST_BYTES];
    line.extend_from_slice(b"\r\n");
    let mut reader = BufReader::with_capacity(13, Cursor::new(line));
    assert_eq!(
        read_request_line(&mut reader)
            .unwrap()
            .unwrap()
            .unwrap()
            .len(),
        MAX_REQUEST_BYTES
    );
}
