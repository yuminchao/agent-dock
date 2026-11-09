use agent_dock_memory::{host::Host, server::Service};
use serde_json::{Value, json};
#[cfg(windows)]
#[test]
fn oversized_memory_response_preserves_rpc_id() {
    let root = tempfile::tempdir().unwrap();
    let host = Host::new(Service::new(root.path().into()).unwrap());
    let response = agent_dock_local_transport::Handler::result_too_large(
        &host,
        &json!({"id":42,"result":"oversized"}),
    );
    assert_eq!(response["id"], 42);
    assert_eq!(response["error"]["code"], "ResultTooLarge");
}
fn call(host: &mut Host, request: Value) -> Value {
    host.dispatch(request.to_string().as_bytes())
}
fn bind(host: &mut Host, connection: &str) -> String {
    call(host,json!({"method":"host.bind","connection_id":connection,"workspace_id":"w","actor":"Organizer"}))["channel"].as_str().unwrap().to_owned()
}
#[test]
fn channel_and_ticket_registries_are_bounded_and_release_cleans_tickets() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "first");
    for _ in 0..256 {
        assert!(
            call(
                &mut host,
                json!({"method":"host.capture","channel":channel})
            )["ticket"]
                .is_string()
        );
    }
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.capture","channel":channel})
        )["error"]["code"],
        "Busy"
    );
    call(
        &mut host,
        json!({"method":"host.release","channel":channel}),
    );
    let channel = bind(&mut host, "replacement");
    assert!(
        call(
            &mut host,
            json!({"method":"host.capture","channel":channel})
        )["ticket"]
            .is_string()
    );
    for n in 0..255 {
        bind(&mut host, &format!("c{n}"));
    }
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.bind","connection_id":"overflow","workspace_id":"w","actor":"User"})
        )["error"]["code"],
        "InvalidRequest"
    );
}
#[test]
fn ticket_cannot_move_between_same_project_channels_or_survive_release() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let a = bind(&mut host, "a");
    let b = bind(&mut host, "b");
    let ticket = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
        .as_str()
        .unwrap()
        .to_owned();
    let request = json!({"id":1,"method":"memory.list"});
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.dispatch_captured","channel":b,"ticket":ticket,"request":request})
        )["error"]["code"],
        "Forbidden"
    );
    call(&mut host, json!({"method":"host.release","channel":a}));
    let a = bind(&mut host, "a");
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.dispatch_captured","channel":a,"ticket":ticket,"request":request})
        )["error"]["code"],
        "Forbidden"
    );
}
#[test]
fn management_envelopes_reject_unknown_duplicate_and_unbound_requests() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    for request in [
        r#"{"method":"host.bind","connection_id":"c","workspace_id":"w","actor":"User","extra":1}"#,
        r#"{"method":"host.bind","connection_id":"c","workspace_id":"w","actor":"User","actor":"Agent"}"#,
        r#"{"method":"host.dispatch","channel":"missing","request":null}"#,
    ] {
        assert!(host.dispatch(request.as_bytes())["error"].is_object());
    }
}
