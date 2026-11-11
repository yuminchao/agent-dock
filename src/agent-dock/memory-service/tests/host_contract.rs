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

#[test]
fn verified_ingest_and_runtime_status_are_host_only() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let organizer = bind(&mut host, "runtime");
    let reply = call(
        &mut host,
        json!({"method":"host.ingest_verified","channel":organizer,"event":{"message_id":"unique-native-1","role":"User","text":"fact","quoted_or_pasted":false,"verified_personal_preference":false}}),
    );
    assert_eq!(reply["accepted"], true);
    let user = call(&mut host,json!({"method":"host.bind","connection_id":"runtime-user","workspace_id":"w","actor":"User"}))["channel"].as_str().unwrap().to_owned();
    let status = call(
        &mut host,
        json!({"method":"host.organizer.status","channel":user}),
    );
    assert_eq!(status["paused_reason"], "model_not_configured");
}

#[test]
fn model_configuration_requires_user_and_explicit_cloud_ack() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let organizer = bind(&mut host, "organizer");
    let user = call(
        &mut host,
        json!({"method":"host.bind","connection_id":"user","workspace_id":"w","actor":"User"}),
    )["channel"]
        .as_str()
        .unwrap()
        .to_owned();
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.model.settings.get","channel":organizer})
        )["error"]["code"],
        "Forbidden"
    );
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.model.settings.get","channel":user})
        )["has_key"],
        false
    );
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.model.settings.configure","channel":user,"endpoint":"https://example.com/v1","model":"test","key":null,"explicit_ack":false})
        )["error"]["code"],
        "ConsentRequired"
    );
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.model.settings.configure","channel":user,"endpoint":"http://127.0.0.1:1/v1","model":"test","key":null,"explicit_ack":false})
        )["has_key"],
        false
    );
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.ingest_verified","channel":user,"event":{"message_id":"x","role":"User","text":"x","quoted_or_pasted":false,"verified_personal_preference":false}})
        )["error"]["code"],
        "Forbidden"
    );
}

#[test]
fn organizer_status_user_permission_and_switch_matrix() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channels:Vec<_>=["User","Agent","Organizer"].into_iter().map(|actor|call(&mut host,json!({"method":"host.bind","connection_id":actor,"workspace_id":"w","actor":actor}))["channel"].as_str().unwrap().to_owned()).collect();
    for enabled in [true, false] {
        call(
            &mut host,
            json!({"method":"host.dispatch","channel":channels[0],"request":{"id":1,"method":"memory.set_enabled","params":{"enabled":enabled}}}),
        );
        for (index, channel) in channels.iter().enumerate() {
            let status = call(
                &mut host,
                json!({"method":"host.organizer.status","channel":channel}),
            );
            if index == 0 {
                assert!(status["paused_reason"].is_string());
            } else {
                assert_eq!(
                    status["error"]["code"],
                    if enabled { "Forbidden" } else { "Disabled" }
                );
            }
        }
    }
}
