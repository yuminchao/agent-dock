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
    let time = source_time();
    let ticket = call(
        &mut host,
        json!({"method":"host.capture","channel":organizer}),
    )["ticket"]
        .as_str()
        .unwrap()
        .to_owned();
    let reply = captured_ingest(&mut host, &organizer, &ticket, time);
    assert_eq!(reply["accepted"], false);
    assert_eq!(reply["reason"], "agent_managed");
    let user = call(&mut host,json!({"method":"host.bind","connection_id":"runtime-user","workspace_id":"w","actor":"User"}))["channel"].as_str().unwrap().to_owned();
    let status = call(
        &mut host,
        json!({"method":"host.organizer.status","channel":user}),
    );
    assert_eq!(status["paused_reason"], "agent_managed");
    assert_eq!(status["independent_model"], false);
}

#[test]
fn removed_model_configuration_remains_user_only_and_never_enables_clients() {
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
        )["error"]["code"],
        "IndependentModelRemoved"
    );
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.model.settings.configure","channel":user,"endpoint":"https://example.com/v1","model":"test","key":null,"explicit_ack":false})
        )["error"]["code"],
        "IndependentModelRemoved"
    );
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.model.settings.configure","channel":user,"endpoint":"http://127.0.0.1:1/v1","model":"test","key":null,"explicit_ack":false})
        )["error"]["code"],
        "IndependentModelRemoved"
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

fn source_time() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_millis() as u64
}
fn captured_ingest(host: &mut Host, channel: &str, ticket: &str, time: u64) -> Value {
    call(
        host,
        json!({"method":"host.ingest_verified_captured","channel":channel,"ticket":ticket,"source_time_ms":time,"event":{"message_id":format!("source-{ticket}"),"role":"User","text":"fact","quoted_or_pasted":false,"verified_personal_preference":false}}),
    )
}
#[test]
fn captured_ingest_is_channel_bound_single_use_and_cross_switch_fenced() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let a = bind(&mut host, "a");
    let b = bind(&mut host, "b");
    let time = source_time();
    let ticket = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
        .as_str()
        .unwrap()
        .to_owned();
    assert_eq!(
        captured_ingest(&mut host, &b, &ticket, time)["error"]["code"],
        "Forbidden"
    );
    assert_eq!(
        captured_ingest(&mut host, &a, &ticket, time)["accepted"],
        false
    );
    assert_eq!(
        captured_ingest(&mut host, &a, &ticket, time)["error"]["code"],
        "Forbidden"
    );
    let old = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
        .as_str()
        .unwrap()
        .to_owned();
    let user = call(
        &mut host,
        json!({"method":"host.bind","connection_id":"user","workspace_id":"w","actor":"User"}),
    )["channel"]
        .as_str()
        .unwrap()
        .to_owned();
    for enabled in [false, true] {
        assert!(call(&mut host,json!({"method":"host.dispatch","channel":user,"request":{"id":1,"method":"memory.set_enabled","params":{"enabled":enabled}}}))["result"].is_object());
    }
    assert_eq!(
        captured_ingest(&mut host, &a, &old, time)["accepted"],
        false
    );
    let fresh = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
        .as_str()
        .unwrap()
        .to_owned();
    assert_eq!(
        captured_ingest(&mut host, &a, &fresh, time)["accepted"],
        false
    );
}
#[test]
fn uncaptured_ingest_cannot_mint_new_authorization() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let a = bind(&mut host, "a");
    assert_eq!(
        call(
            &mut host,
            json!({"method":"host.ingest_verified","channel":a,"event":{"message_id":"old","role":"User","text":"fact","quoted_or_pasted":false,"verified_personal_preference":false}})
        )["error"]["code"],
        "Forbidden"
    );
}

#[test]
fn captured_batch_consumes_one_ticket_for_multiple_verified_events() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let a = bind(&mut host, "batch");
    let time = source_time();
    let ticket = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
        .as_str()
        .unwrap()
        .to_owned();
    let events:Vec<Value>=(0..2).map(|i|json!({"source_time_ms":time,"event":{"message_id":format!("batch-{i}"),"role":"User","text":"fact","quoted_or_pasted":false,"verified_personal_preference":false}})).collect();
    let request = json!({"method":"host.ingest_verified_batch_captured","channel":a,"ticket":ticket,"events":events});
    let result = call(&mut host, request.clone());
    assert_eq!(result["results"][0]["accepted"], false);
    assert_eq!(result["results"][0]["reason"], "agent_managed");
    assert_eq!(result["results"][1]["accepted"], false);
    assert_eq!(call(&mut host, request)["error"]["code"], "Forbidden");
}
#[test]
fn capture_tokens_do_not_alias_after_host_restart() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let a = bind(&mut host, "a");
    let old = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
        .as_str()
        .unwrap()
        .to_owned();
    drop(host);
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let a = bind(&mut host, "a");
    let fresh = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
        .as_str()
        .unwrap()
        .to_owned();
    assert_ne!(old, fresh);
    assert_eq!(
        captured_ingest(&mut host, &a, &old, source_time())["error"]["code"],
        "Forbidden"
    );
}

#[test]
fn delayed_off_sources_and_cutoff_survive_restart_and_no_sources_are_ingested() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let user = call(
        &mut host,
        json!({"method":"host.bind","connection_id":"user","workspace_id":"w","actor":"User"}),
    )["channel"]
        .as_str()
        .unwrap()
        .to_owned();
    let toggle = |host: &mut Host, enabled: bool| {
        call(
            host,
            json!({"method":"host.dispatch","channel":user,"request":{"id":1,"method":"memory.set_enabled","params":{"enabled":enabled}}}),
        )
    };
    assert!(toggle(&mut host, false)["result"].is_object());
    let during_off = source_time();
    assert!(toggle(&mut host, true)["result"].is_object());
    let settings: Value =
        serde_json::from_slice(&std::fs::read(root.path().join("settings.json")).unwrap()).unwrap();
    let cutoff = settings["last_enable_cutoff_ms"].as_u64().unwrap();
    drop(host);
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let a = bind(&mut host, "a");
    for time in [during_off, cutoff, u64::MAX] {
        let ticket = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
            .as_str()
            .unwrap()
            .to_owned();
        assert_eq!(
            captured_ingest(&mut host, &a, &ticket, time)["accepted"],
            false
        );
    }
    std::thread::sleep(std::time::Duration::from_millis(2));
    let time = source_time();
    assert!(time > cutoff);
    let ticket = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
        .as_str()
        .unwrap()
        .to_owned();
    assert_eq!(
        captured_ingest(&mut host, &a, &ticket, time)["accepted"],
        false
    );
}

#[test]
fn release_capture_reclaims_empty_poll_slots_and_rejects_foreign_revoke() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let a = bind(&mut host, "a");
    let b = bind(&mut host, "b");
    for _ in 0..300 {
        let ticket = call(&mut host, json!({"method":"host.capture","channel":a}))["ticket"]
            .as_str()
            .unwrap()
            .to_owned();
        assert_eq!(
            call(
                &mut host,
                json!({"method":"host.release_capture","channel":b,"ticket":ticket})
            )["error"]["code"],
            "Forbidden"
        );
        let request = json!({"method":"host.release_capture","channel":a,"ticket":ticket});
        assert_eq!(call(&mut host, request.clone())["released"], true);
        assert_eq!(call(&mut host, request)["error"]["code"], "Forbidden");
        assert_eq!(
            captured_ingest(&mut host, &a, &ticket, source_time())["error"]["code"],
            "Forbidden"
        );
    }
}
