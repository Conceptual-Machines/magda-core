# Test sources
set(TEST_SOURCES
    audio/test_vst3_preset.cpp
    automation/test_auto_tempo.cpp
    clips/test_audio_clip_source_display.cpp
    clips/test_clip_bpm_invariant.cpp
    audio/test_source_pool.cpp
    audio/test_spectrogram_cache.cpp
    audio/test_comp_render.cpp
    audio/test_waveform_peak_cache.cpp
    clips/test_clip_event_model.cpp
    clips/test_clip_tempo_sequences.cpp
    clips/test_clip_tempo_detection_sequences.cpp
    clips/test_beat_mode_and_loop.cpp
    clips/test_clip_schema_migration.cpp
    clips/test_label_regions.cpp
    audio/test_audio_source_length.cpp
    audio/test_audio_export.cpp
    audio/test_audio_to_midi.cpp
    project/test_command.cpp
    agents/test_command_model.cpp
    agents/test_command_model_downloader.cpp
    agents/test_ranged_download.cpp
    agents/test_unigram_tokenizer.cpp
    agents/test_command_model_onnx.cpp
    agents/test_speech_transcriber.cpp
    agents/test_user_agents.cpp
    agents/test_skill_bundle.cpp
    utilities/test_interfaces.cpp
    utilities/test_ranges_helpers.cpp
    midi/test_midi_clip_sync.cpp
    midi/test_midi_clip_split.cpp
    midi/test_midi_legato.cpp
    midi/test_midi_split_glue.cpp
    midi/test_midi_note_mute.cpp
    midi/test_midi_note_resize.cpp
    midi/test_midi_key_scale.cpp
    midi/test_midi_offset.cpp
    midi/test_midi_export_range.cpp
    midi/test_midi_file_reader.cpp
    clips/test_pianoroll_note_position.cpp
    clips/test_pianoroll_shown_content.cpp
    devices/test_nested_racks.cpp
    extensions/test_exclusive_view_modes.cpp
    extensions/test_mode_content_row_height.cpp
    extensions/test_mode_inspector_section.cpp
    extensions/test_mode_corner.cpp
    extensions/test_extensions.cpp
    extensions/test_link_router.cpp
    extensions/test_track_row_extensions.cpp
    extensions/test_rack_view_extensions.cpp
    extensions/test_transport_extensions.cpp
    extensions/test_track_decorations.cpp
    extensions/test_midi_event_generators.cpp
    extensions/test_drawer_lanes.cpp
    extensions/test_articulations.cpp
    # The inspector sections the user hides, kept in the preferences (#3890)
    ui/test_inspector_sections.cpp
    # An extension's device faceplates (#3535)
    ui/test_device_faceplate_registry.cpp
    ui/test_registered_presentation.cpp
    ../magda/daw/ui/components/chain/compiled/DevicePresentationRegistry.cpp
    ../magda/daw/ui/components/chain/slot/DeviceFaceplateRegistry.cpp
    devices/test_rack_audio.cpp
    automation/test_modulation.cpp
    automation/test_articulation_modulator_model.cpp
    controllers/test_control_target.cpp
    devices/test_chain_fingerprint.cpp
    devices/test_chain_info_copy.cpp
    devices/test_drum_grid_pad_commands.cpp
    devices/test_pad_settings.cpp
    devices/test_drum_grid_pad_channels.cpp
    audio/test_track_meters.cpp
    devices/test_pad_path_types.cpp
    devices/test_device_parameter_text.cpp
    devices/test_structural_undo_roundtrip.cpp
    devices/test_chain_walk.cpp
    devices/test_structural_matrix.cpp
    devices/test_drum_grid_pads.cpp
    devices/test_drum_grid_pads_corpus.cpp
    devices/test_chain_routing_model.cpp
    devices/test_post_fx_chain.cpp
    routing/test_group_tracks_and_macros.cpp
    utilities/test_parameter_utils.cpp
    utilities/test_parameter_conversion_parity.cpp
    agents/test_openai_url.cpp
    agents/test_llm_tool_calls.cpp
    agents/test_generic_sound_design_parameters.cpp
    project/test_update_checker.cpp
    project/test_project_version_migration.cpp
    devices/test_plugin_loading.cpp
    devices/test_plugin_format.cpp
    devices/test_device_authored_state.cpp
    devices/test_analyser_defaults.cpp
    devices/test_sampler_model_edits.cpp
    devices/test_faust_model_edits.cpp
    devices/test_device_catalog_parameters.cpp
    devices/test_device_manifests.cpp
    # Device presets in the SDK's portable envelope (#2939)
    devices/test_device_preset_envelope.cpp
    # Rack and plugin-native presets dropped on a chain or a device slot (#1329)
    devices/test_preset_drops.cpp
    # Racks listed and dropped as devices from the browser (#3417)
    devices/test_rack_devices.cpp
    devices/test_monitor_correction_placement.cpp
    devices/test_device_state_hydration.cpp
    devices/test_internal_plugin_registry.cpp
    # Engine-neutral internal device state schema v2 (issue #1887)
    devices/test_device_state_codec.cpp
    devices/test_saved_device_state.cpp
    devices/test_chord_engine_device.cpp
    # All-notes-off beside the events, which the instrument used to drop (#2418)
    devices/test_instrument_panic.cpp
    devices/test_polysynth_filters.cpp
    devices/test_polysynth_unison.cpp
    devices/test_fm_filter.cpp
    # Per-voice MPE on the compiled synths (#1569)
    devices/test_mpe_per_voice.cpp
    # An idle instrument skips its render, exactly (#2786)
    devices/test_instrument_idle.cpp
    devices/test_pianoforte.cpp
    devices/test_polysynth_fresh.cpp
    devices/test_keys.cpp
    devices/test_device_sdk_handles.cpp
    devices/test_device_sdk_state.cpp
    devices/test_external_insert_registry.cpp
    devices/test_insert_capture.cpp
    devices/test_plugin_window_manager.cpp
    devices/test_plugin_capabilities.cpp
    devices/test_plugin_preferences.cpp
    devices/test_plugin_browser_metadata_merge.cpp
    devices/test_plugin_browser_order.cpp
    devices/test_plugin_metadata_store.cpp
    devices/test_external_plugin_lookup.cpp
    # The ARA musical context and region times, without a plugin (#1579).
    audio/test_ara_conversions.cpp
    devices/test_prune_missing_plugins.cpp
    devices/test_plugin_service_state.cpp
    devices/test_known_plugin_list_duplicates.cpp
    devices/test_device_parameter_pagination.cpp
    devices/test_mutable_clouds.cpp
    devices/test_mutable_resampler.cpp
    devices/test_mutable_elements_retrigger.cpp
    devices/test_mutable_tails.cpp
    devices/test_mutable_rings_chord.cpp
    devices/test_arpeggiator_event_time.cpp
    devices/test_arpeggiator_input.cpp
    devices/test_arpeggiator_passthru.cpp
    devices/test_arpeggiator_swing.cpp
    devices/test_arpeggiator_transport.cpp
    devices/test_midi_strum_lifecycle.cpp
    devices/test_midi_strum_provenance.cpp
    devices/test_midi_note_rules.cpp
    devices/test_midi_key_filter_devices.cpp
    devices/test_device_ui_context.cpp
    devices/test_device_telemetry_sources.cpp
    ui/test_levels_ui.cpp
    ui/test_envelope_mask.cpp
    ui/test_drum_voice_layout.cpp
    ../magda/daw/ui/components/chain/compiled/DrumVoiceLayout.cpp
    # LevelsUI builds into magda_daw_app, so the tests need its implementation
    # directly - along with FontManager, which its themed button LookAndFeel pulls in.
    ../magda/daw/ui/components/chain/custom_ui/LevelsUI.cpp
    ../magda/daw/ui/themes/FontManager.cpp
    ../magda/daw/ui/components/common/MagdaAlertWindow.cpp
    devices/test_chain_node_path_drag.cpp
    # ChainNodePathDrag builds into magda_daw_app, so the tests need it directly.
    ../magda/daw/ui/components/chain/ChainNodePathDrag.cpp
    ui/test_preview_stretch_source.cpp
    # PreviewStretchSource builds into magda_daw_app, so the tests need it directly.
    ../magda/daw/ui/components/common/PreviewStretchSource.cpp
    ui/test_momentary_param_button.cpp
    ui/test_clip_slot_button.cpp
    ui/test_piano_roll_keyboard.cpp
    # The piano roll builds into magda_daw_app, so the tests need these directly.
    ../magda/daw/ui/components/pianoroll/PianoRollKeyboard.cpp
    ../magda/daw/ui/components/pianoroll/MidiEditorKey.cpp
    ../magda/daw/ui/components/pianoroll/PitchFoldMap.cpp
    clips/test_waveform_editor_absolute_mode.cpp
    clips/test_clip_batch_edit.cpp
    clips/test_slice_to_drum_grid.cpp
    clips/test_clip_commands.cpp
    clips/test_midi_fold_invariants.cpp
    clips/test_midi_clip_spec.cpp
    clips/test_clip_state_capture.cpp
    clips/test_warp_marker_commands.cpp
    clips/test_clip_gain_envelope.cpp
    clips/test_clip_crossfades.cpp
    clips/test_clip_occlusion.cpp
    # Ghost clips / link groups (issue #12)
    clips/test_ghost_clips.cpp
    clips/test_clip_resize_operations.cpp
    midi/test_midi_clip_resize_left.cpp
    clips/test_looped_waveform_tile.cpp
    clips/test_free_audio_tempo_map.cpp
    project/test_project_serialization.cpp
    project/test_project_store.cpp
    project/test_json_writer.cpp
    project/test_version_history.cpp
    project/test_project_decode.cpp
    project/test_recovery_session.cpp
    project/test_track_chain_presets.cpp
    # Real projects and presets saved by released versions (#2079). Model-level:
    # the load, the migrations it runs and the links it repoints need no engine.
    # The v1 -> v2 device state conversion does, and lives in
    # project/test_legacy_corpus_migration_juce.cpp.
    project/test_legacy_corpus.cpp
    # The smoke project set (#2782): each expectation file parses and matches
    # the project beside it.
    project/test_smoke_expectations.cpp
    devices/test_persisted_enum_pins.cpp
    devices/test_device_param_migrations.cpp
    project/test_project_document_adapters.cpp
    # The curves a project saves read through the SDK curve schema (#2931)
    project/test_curve_schema_roundtrip.cpp
    # Unsaved-changes tracking across the undo stack and project boundaries
    project/test_project_dirty_tracking.cpp
    # Undo steps keep their author and a revision stamp (#3486)
    project/test_undo_step_authors.cpp
    project/test_project_teardown.cpp
    clips/test_session_clip_playback.cpp
    clips/test_recorded_midi_clip_creation.cpp
    clips/test_record_take_undo.cpp
    clips/test_recorded_audio_clip_creation.cpp
    devices/test_sidechain_triggers.cpp
    devices/test_gain_envelope_device.cpp
    devices/test_spectral_fx.cpp
    automation/test_curve_editor_preview.cpp
    automation/test_automation_curve_simplifier.cpp
    # Bake modulation to automation (issue #162)
    automation/test_modulation_baker.cpp
    # Clip-based automation lanes: gap-hold + bake flattener (issue #1087)
    automation/test_automation_clip_lanes.cpp
    devices/test_plugin_service_teardown.cpp
    devices/test_scan_report.cpp
    devices/test_drum_grid_native.cpp
    devices/test_sampler_media_model.cpp
    # The sampler's one cross-thread boundary (#2384): what the audio thread may
    # read about the loaded sound, with the installed sound itself immutable.
    devices/test_sampler_playback.cpp
    devices/test_sampler_zones.cpp
    devices/test_sampler_import.cpp
    devices/test_sampler_articulations.cpp
    devices/test_sampler_variations.cpp
    devices/test_soundfont_import.cpp
    devices/test_sampler_parts.cpp
    ui/test_velocity_lane_utils.cpp
    ui/test_circle_of_fifths.cpp
    utilities/test_grid_constants.cpp
    utilities/test_time_signature_map.cpp
    utilities/test_ui_scale.cpp
    media/test_media_explorer_preview_state.cpp
    ui/test_timeline_loop_activation.cpp
    ui/test_timeline_horizontal_mapping.cpp
    ui/test_timeline_marker_navigation.cpp
    routing/test_multi_out_tracks.cpp
    audio/test_freeze_track.cpp
    agents/test_dsl_add_chord.cpp
    agents/test_dsl_add_arpeggio.cpp
    agents/test_dsl_track_workflow.cpp
    agents/test_agent_device_catalog.cpp
    agents/test_chord_agent.cpp
    agents/test_llm_client_provider.cpp
    dsp/test_faust_agent.cpp
    # The prompts' worked examples must satisfy the validator (Faust instrument
    # [idx:N] report)
    dsp/test_faust_prompt_examples.cpp
    agents/test_dsl_contains_statement.cpp
    agents/test_dsl_project_commands.cpp
    agents/test_dsl_rack_commands.cpp
    agents/test_scale_detection.cpp
    # The sequencing core's rules - rests, ties, glides, gates, probability -
    # away from any device (#2313)
    # A step pattern in the model's device state document (#2313)
    devices/test_step_pattern_state.cpp
    # Coalescing a pattern drag into one undo step, and only that drag (#2335)
    devices/test_step_pattern_commands.cpp
    devices/test_step_sequencer_state.cpp
    midi/test_step_sequencer_identity.cpp
    # Handing a published pattern to the audio thread a block at a time (#2335)
    utilities/test_string_table.cpp
    # Guards the juce::String(const char*) ASCII-decode trap (#1858 follow-up)
    utilities/test_non_ascii_string_literals.cpp
    # Arrangement pointer hit tester (#1719)
    ui/test_arrangement_hit_tester.cpp
    # Where a chain's insert strip shows (#3635)
    ui/test_chain_insert_slot.cpp
    # Curve-view readout stays inside the plot (#2072)
    automation/test_curve_label_layout.cpp
    # Transport sections measure themselves instead of estimating (#2071/#2074).
    # TransportLayout builds into magda_daw_app, so pull its implementation in.
    ui/test_transport_layout.cpp
    ../magda/daw/ui/panels/TransportLayout.cpp
    # The CPU readout's tick for the slowest block against its deadline (#3375)
    ui/test_cpu_deadline_mark.cpp
    # Hardware channels labelled by the interface's own names (#2734)
    ui/test_channel_labels.cpp
    ui/test_overwrite_prompt.cpp
    ui/test_pinned_section_policy.cpp
    # Tracktion's saved audio interface, migrated to AudioIOService (#2746)
    audio/test_legacy_audio_settings.cpp
    # The CPU readout averaged over whole windows, not a few blocks
    audio/test_callback_load.cpp
    # Each xrun with its time and the callbacks before it (#3386, #3401)
    audio/test_xrun_log.cpp
    # Hardware channels named as saved routes name them (#2747)
    audio/test_hardware_route_names.cpp
    # JACK devices listing a card's own ports, not PipeWire's monitors (#3107)
    audio/test_jack_audio_backend.cpp
    # The input levels behind the input menu's meters
    ui/test_hardware_input_levels.cpp
    # What the speech model expects, and where its words go in the chat's input box (#3944)
    ui/test_voice_text.cpp
    ../magda/daw/ui/components/mixer/HardwareInputLevels.cpp
    # Panel tab layout survives a restart (#2103). The panel sources live in
    # magda_daw_app rather than the magda_daw library, so pull them in directly.
    ui/test_panel_tab_persistence.cpp
    ../magda/daw/ui/panels/state/PanelController.cpp
    ../magda/daw/ui/panels/content/PanelContent.cpp
    # The Settings window's change count and Restore defaults (#3162)
    ui/test_settings_section.cpp
    ../magda/daw/ui/dialogs/settings/SettingsSection.cpp
    project/test_config_path_redirect.cpp
    # Keyboard clip nudging (#1957)
    # Which engine a run comes up on (#2559): the variable, the setting, and the
    # order between them.
    clips/test_clip_nudge.cpp
    # The MPE pitch glide's curve (#2198): the shape the piano roll draws, the
    # compiler compiles and the Tracktion bridge hands over, and the inverse the
    # bend gesture drives it by.
    clips/test_pitch_expression_curve.cpp
    # Where a clip drag may land (#2179): the pure index rules that step the
    # ghost over a lane it cannot land on. The panel driving them is in
    # magda_juce_tests, which is where a TrackContentPanel can exist.
    clips/test_clip_drag_targets.cpp
    clips/test_mono_note_processor.cpp
    routing/test_sends_and_track_deletion.cpp
    # Internal track-to-track routing (issue #1690)
    routing/test_internal_track_routing.cpp
    routing/test_track_api_routing.cpp
    routing/test_track_api_sends.cpp
    routing/test_master_track_serialization.cpp
    project/test_utility_width_migration.cpp
    controllers/test_legacy_device_aliases.cpp
    agents/test_automation_agent.cpp
    agents/test_mix_analysis_agent.cpp
    agents/test_mix_analysis_audio.cpp
    routing/test_console_routing.cpp
    agents/test_conversation_store.cpp
    agents/test_fast_inference_policy.cpp
    agents/test_agent_tool_bridge.cpp
    agents/test_chat_assistant.cpp
    agents/test_chat_model_state.cpp
    remote/test_remote_change_preview.cpp
    agents/test_console_agent_orchestrator.cpp
    agents/test_console_arrangement_notes.cpp
    agents/eval_console_arrangement.cpp
    midi/test_midi_context.cpp
    agents/test_llama_model_manager.cpp
    routing/test_track_reorder.cpp
    # What each track type declares about itself (#2172)
    routing/test_track_type_traits.cpp
    # New tracks take their post-FX fader side from the preference (#2094)
    devices/test_post_fx_fader_default.cpp
    automation/test_automation_modes.cpp
    automation/test_automation_stepped_targets.cpp
    automation/test_automation_singleton.cpp
    automation/test_tempo_lane_native.cpp
    agents/test_instruction_executor_context.cpp
    # Faust pool refactor (Phase 1: metadata parser)
    dsp/test_block_math.cpp
    dsp/test_faust_metadata_parser.cpp
    dsp/test_faust_ui_harvester.cpp
    dsp/test_faust_device_layout.cpp
    # Device layouts build into magda_daw_app, so layout tests need their implementations directly.
    ../magda/daw/ui/components/chain/layout/StandardDeviceLayout.cpp
    ../magda/daw/ui/components/chain/layout/FaustDeviceLayout.cpp
    ../magda/daw/ui/components/chain/layout/CompiledFaustDeviceLayout.cpp
    ../magda/daw/ui/components/chain/slot/DeviceSlotParamLayoutFactory.cpp
    dsp/test_faust_param_pool.cpp
    dsp/test_faust_param_info.cpp
    dsp/test_faust_patch_info.cpp
    dsp/test_faust_custom_view.cpp
    # Runtime execution backend (interp / wasm+wasmtime), issue #1382
    dsp/test_faust_backend.cpp
    # Parameter alias system tests (PR 1)
    controllers/test_param_name_normalize.cpp
    controllers/test_alias_parser.cpp
    # Parameter alias system tests (PR 2)
    controllers/test_alias_registry.cpp
    # Parameter alias system tests (PR 3)
    controllers/test_alias_resolver.cpp
    # Track / master level writes driven by control surfaces
    routing/test_track_level_control_writes.cpp
    # Parameter alias system tests (PR 4 -- AutoAliasGenerator)
    controllers/test_alias_auto_gen.cpp
    # Parameter alias system tests (PR 5 -- CuratedAliasLoader)
    controllers/test_curated_alias_loader.cpp
    # Parameter alias system tests (PR 7 -- Automation alias targets)
    automation/test_automation_alias_targets.cpp
    # Controller data model tests (issue #1050 -- Phase A)
    controllers/test_binding_transform.cpp
    # OSC control surfaces (issue #1757)
    controllers/test_osc_address.cpp
    controllers/test_osc_packet.cpp
    controllers/test_osc_router.cpp
    controllers/test_osc_command_sink.cpp
    controllers/test_osc_bindings.cpp
    controllers/test_osc_feedback.cpp
    # Relative transport seek (#1987)
    ui/test_transport_seek.cpp
    # Controller registry tests (issue #1050 -- Phase B)
    controllers/test_controller_registry.cpp
    controllers/test_binding_registry.cpp
    # Controller router tests (issue #1050 -- Phase C)
    controllers/test_controller_router.cpp
    # Gesture router tests (epic:command-registry -- #21)
    controllers/test_gesture_router.cpp
    # Key mapping persistence tests (epic:command-registry -- #20)
    controllers/test_key_mapping_store.cpp
    # Edit-tool keys per editor (#3871)
    controllers/test_edit_tool_keys.cpp
    ui/test_menu_manager.cpp
    # MenuManager builds into magda_daw_app, so the tests need its implementation directly.
    ../magda/daw/ui/windows/MenuManager.cpp
    # MIDI device identifier matcher tests (issue #1050)
    controllers/test_midi_device_match.cpp
    # MIDI Learn session tests (issue #924)
    controllers/test_midi_learn.cpp
    # Controller profile tests (issue #1052)
    controllers/test_controller_profile.cpp
    # Lua runtime tests (issue #29)
    agents/test_lua_runtime.cpp
    # Lua bindings tests (issue #30 - bind MagdaApi)
    agents/test_magda_api_lua_bindings.cpp
    remote/test_remote_api_contract.cpp
    remote/test_remote_openrpc.cpp
    remote/test_session_scene_lifecycle.cpp
    remote/test_remote_permissions.cpp
    remote/test_remote_permission_conformance.cpp
    remote/test_remote_service.cpp
    remote/test_remote_mpe_expression.cpp
    remote/test_remote_note_mute.cpp
    remote/test_remote_rack_channels.cpp
    remote/test_remote_markers.cpp
    remote/test_remote_view.cpp
    remote/test_remote_track_roles.cpp
    remote/test_remote_track_volume_db.cpp
    remote/test_remote_device_telemetry.cpp
    remote/test_remote_xruns.cpp
    remote/test_transport_api_engine_state.cpp
    remote/test_remote_jobs.cpp
    remote/test_remote_report_fit.cpp
    remote/test_remote_paths.cpp
    remote/test_remote_engine_jobs.cpp
    remote/test_remote_changes.cpp
    remote/test_remote_edit_stream.cpp
    remote/test_remote_edit_scope.cpp
    remote/test_remote_subscriptions.cpp
    remote/test_remote_model_bridge.cpp
    remote/test_remote_mcp.cpp
    remote/test_remote_mcp_server.cpp
    remote/test_remote_mcp_bridge.cpp
    remote/test_mcp_sse_parser.cpp
    remote/test_remote_websocket_server.cpp
    remote/test_remote_api_host.cpp
    devices/test_device_api.cpp
    devices/test_plugin_parameter_config_store.cpp
    devices/test_device_parameter_scan.cpp
    # Rack and chain addressing at depth through the facade (issue #1993)
    remote/test_track_api_nested_racks.cpp
    automation/test_automation_api_surface.cpp
    # Lua controller tests (issue #592 - MIDI dispatch)
    controllers/test_lua_controller.cpp
    # Focused device API tests
    integration/test_focused_api_live.cpp
    # SelectionManager listener reentrancy
    ui/test_selection_manager_listeners.cpp
    # Configurable user data paths
    project/test_app_paths.cpp
    # Mixing pt2 (issue #1388) - per-track loudness/level/stereo measurement DSP
    audio/test_lcg48_random.cpp
    # Mixing pt2 (issue #1390) - inter-track frequency masking detector
    audio/test_masking_detector.cpp
    audio/test_track_measurement_leases.cpp
    # Mixing pt2 (issue #1390) - per-track band spectrum (FFT bin -> band mapping)
    audio/test_band_spectrum.cpp
    # Loudness range in the mix analysis (#3079)
    audio/test_mix_analysis_loudness_range.cpp
    audio/test_mix_analysis_bands.cpp
    audio/test_mix_analysis_transport.cpp
    # Spectrum Analyzer overlap, columns and note readout (#3185)
    audio/test_spectrum_analysis.cpp
    # Oscilloscope trigger, interpolation and envelope (#3186)
    audio/test_scope_analysis.cpp
    audio/test_clip_health.cpp
    audio/test_pitch_tracker.cpp
    audio/test_phase_alignment.cpp
    audio/test_speech_analysis.cpp
    # Media database (issue #768) - Phase A: SQLite skeleton
    media/test_media_database.cpp
    # Media database (issue #768) - Phase B: scanner + path rules
    media/test_media_db_scan.cpp
    media/test_media_db_path_rules.cpp
    # Media database (issue #768) - Phase C: audio features
    media/test_media_db_audio_features.cpp
    # Media database (issue #768) - Phase D: CLAP audio encoder + mel
    media/test_media_db_clap_encoder.cpp
    # Media database (issue #768) - Phase D2: CLAP text encoder
    media/test_media_db_clap_text_encoder.cpp
    # Media database (issue #768) - Phase D3: RoBERTa tokenizer
    media/test_media_db_roberta_tokenizer.cpp
    # Media database (issue #768) - Phase E1: MediaDbIndexer
    media/test_media_db_indexer.cpp
    # What a producer called a file (#2674)
    media/test_path_shape_hint.cpp
    # Tempo measured from the audio, and what it scores on a real library
    media/test_tempo_estimator.cpp
    media/test_tempo_estimator_corpus.cpp
    media/test_tempo_hints.cpp
    # Media database (issue #768) - Phase E2: MediaDbQuery (hybrid search)
    media/test_media_db_query.cpp
    # Media database (issue #1319) - CLAP zero-shot tagging
    media/test_media_db_zero_shot_tags.cpp
    # Which devices a preset loads (#3467)
    media/test_preset_category.cpp
    media/test_preset_db_indexer.cpp
    audio/test_limiter_dsp.cpp
    # Stem separation (issue #1288) - HPSS DSP engine + Demucs OLA geometry
    audio/test_hpss_separator.cpp
    audio/test_demucs_chunking.cpp
    audio/test_demucs_separator.cpp
    audio/test_spleeter_separator.cpp
    core/test_addressed_parameters.cpp
    core/test_instance_inbox.cpp
    core/test_launch_command.cpp
    core/test_midi_clock_config.cpp
    midi/test_midi_bridge_handoff.cpp
    core/test_device_parameter_list.cpp
    core/test_device_info_predicates.cpp
    core/test_track_availability.cpp
    core/test_chain_note_delay_edit.cpp
    core/test_variation_picker.cpp
    core/test_rack_variations.cpp
    core/test_rack_channels.cpp
    core/test_variation_keys.cpp
    core/test_id_ranges.cpp
    core/test_insert_cc_knobs.cpp
    core/test_four_osc_translation.cpp
    core/test_ranges_helpers.cpp
)

# Native audio engine (epic #1882). The engine is a dark target with no TE and
# no UI, but its compiler is exercised here: the model fixtures it compiles are
# plain value types, so the plan tests are ordinary model-level Catch2 tests.
    list(APPEND TEST_SOURCES clips/test_session_arrangement_capture.cpp)
    list(APPEND TEST_SOURCES engine/test_render_plan_compiler.cpp)
    list(APPEND TEST_SOURCES engine/test_render_plan_executor.cpp)
    list(APPEND TEST_SOURCES engine/test_parallel_executor.cpp)
    list(APPEND TEST_SOURCES engine/test_render_thread_pool.cpp)
    list(APPEND TEST_SOURCES engine/test_realtime_priority.cpp)
    list(APPEND TEST_SOURCES engine/test_render_denormals.cpp)
    list(APPEND TEST_SOURCES engine/test_plan_layout.cpp)
    # Value-driven liveness: muted and unused pure audio work is omitted while
    # sources, stateful ops and observable taps keep running (#2627).
    list(APPEND TEST_SOURCES engine/test_plan_required_ops.cpp)
    list(APPEND TEST_SOURCES engine/test_required_ops_benchmark.cpp)
    # The note-range gate a pad chain needs (#2200).
    list(APPEND TEST_SOURCES engine/test_plan_note_gate.cpp)
    # A pad's notes across its layers by their zones (#3007).
    list(APPEND TEST_SOURCES engine/test_plan_zone_split.cpp)
    # A rack chain's note delay (#3578).
    list(APPEND TEST_SOURCES engine/test_chain_note_delay.cpp)
    list(APPEND TEST_SOURCES engine/test_pad_choke.cpp)
    # A rack's variations, one per hit (#3915).
    list(APPEND TEST_SOURCES engine/test_rack_hits.cpp)
    # The multiband rack crossover.
    list(APPEND TEST_SOURCES engine/test_band_splitter.cpp)
    # The panic flag beside a MIDI port (#2418).
    list(APPEND TEST_SOURCES engine/test_plan_midi_panic.cpp)
    # A stretcher primed off the audio thread for a start the pool saw coming (#2786)
    list(APPEND TEST_SOURCES engine/test_stretch_standby.cpp)
    # The one-block carry a cut routing loop is rejoined through (#2612).
    list(APPEND TEST_SOURCES engine/test_plan_feedback_carry.cpp)
    list(APPEND TEST_SOURCES engine/test_plan_handoff.cpp)
    list(APPEND TEST_SOURCES engine/test_render_ahead.cpp)
    # Session tracks rendered ahead from copies of their launch handles (#3316).
    list(APPEND TEST_SOURCES engine/test_render_ahead_session.cpp)
    # An instrument moving sides as a selection plays it (#1898).
    list(APPEND TEST_SOURCES engine/test_render_ahead_played.cpp)
    list(APPEND TEST_SOURCES engine/test_tracks_being_played.cpp)
    list(APPEND TEST_SOURCES engine/test_held_auditions.cpp)
    # Each track's share of the period, for the CPU view (#3357).
    list(APPEND TEST_SOURCES engine/test_render_load_shares.cpp)
    list(APPEND TEST_SOURCES engine/test_modulation_liveness.cpp)
    list(APPEND TEST_SOURCES engine/test_plan_pad_rack.cpp)
    list(APPEND TEST_SOURCES engine/test_plan_insert.cpp)
    list(APPEND TEST_SOURCES engine/test_plan_diff.cpp)
    # Rack nesting, recursion and op-key identity (#2137). Reaches the parameter
    # table as well as the plan, because the nearest-scope rule the two resolve
    # against is what has to agree across a nesting change.
    list(APPEND TEST_SOURCES engine/test_plan_rack_nesting.cpp)
    list(APPEND TEST_SOURCES engine/test_plan_crossfade.cpp)
    # Plan goldens (#2076). Fixtures and runner both reach into magda_engine.
    list(APPEND TEST_SOURCES PlanGoldenFixtures.cpp)
    list(APPEND TEST_SOURCES engine/test_plan_goldens.cpp)
    # Differ property tests over random edit sequences (#2077). The vocabulary
    # and the session the properties publish into are model-only, so they build
    # here beside the runner rather than needing a te::Edit.
    list(APPEND TEST_SOURCES PlanEditSequence.cpp)
    list(APPEND TEST_SOURCES PlanEditHarness.cpp)
    list(APPEND TEST_SOURCES engine/test_plan_edit_properties.cpp)
    list(APPEND TEST_SOURCES engine/test_engine_session.cpp)
    list(APPEND TEST_SOURCES engine/test_live_midi_collector.cpp)
    list(APPEND TEST_SOURCES engine/test_live_midi_routing.cpp)
    list(APPEND TEST_SOURCES engine/test_hardware_input_map.cpp)
    # The parameter lane (#2116). The lanes are fed by hand, so the precedence
    # rules are testable before anything writes them.
    list(APPEND TEST_SOURCES engine/test_param_lane.cpp)
    # The parameter table (#2117): addressing, the link graph and publication.
    list(APPEND TEST_SOURCES engine/test_param_table.cpp)
    # Automation lanes baked into the parameter lane (#2118).
    list(APPEND TEST_SOURCES engine/test_automation_bake.cpp)
    # The LFO engine: shapes, rates, triggers and gates (#2119).
    list(APPEND TEST_SOURCES engine/test_mod_lfo.cpp)
    # The remaining three modifier engines, and the feeds two of them need
    # (#2120): the envelope's gate, the walk, and the follower's source.
    list(APPEND TEST_SOURCES engine/test_mod_adsr.cpp)
    list(APPEND TEST_SOURCES engine/test_mod_random.cpp)
    list(APPEND TEST_SOURCES engine/test_mod_follower.cpp)
    list(APPEND TEST_SOURCES engine/test_mod_feeds.cpp)
    list(APPEND TEST_SOURCES engine/test_chain_midi_out.cpp)
    list(APPEND TEST_SOURCES engine/test_mod_sample_identity.cpp)
    # Note-triggered modifiers at the note's sample (#3530).
    list(APPEND TEST_SOURCES engine/test_mod_note_timing.cpp)
    list(APPEND TEST_SOURCES engine/test_mod_extension.cpp)
    list(APPEND TEST_SOURCES engine/test_articulation_modulator.cpp)
    # Macros at track, rack and device scope (#2121): which array a path
    # names, nested racks, and a macro reaching a modifier's rate.
    list(APPEND TEST_SOURCES engine/test_param_macros.cpp)
    # What the UI reads back (#2122): the modifier's output and the parameter's
    # resolved value, published by the block that produced them.
    list(APPEND TEST_SOURCES engine/test_value_taps.cpp)
    # The host copying them into the model for the envelope and follower displays.
    list(APPEND TEST_SOURCES engine/test_modifier_readouts.cpp)
    # A Drum Grid's modifiers and macros reaching its pads. ParamLinkResolver builds into
    # magda_daw_app, so the test needs it directly.
    list(APPEND TEST_SOURCES engine/test_pad_modulation_scope.cpp)
    list(APPEND TEST_SOURCES ../magda/daw/ui/components/chain/params/ParamLinkResolver.cpp)
    list(APPEND TEST_SOURCES engine/test_tempo_map.cpp)
    list(APPEND TEST_SOURCES engine/test_transport_clock.cpp)
    # What crosses between the transport and a Link session (#3189).
    list(APPEND TEST_SOURCES engine/test_link_start_stop.cpp)
    # MIDI clock out with the transport (#3190).
    list(APPEND TEST_SOURCES engine/test_midi_clock_out.cpp)
    list(APPEND TEST_SOURCES engine/test_midi_clock_tracker.cpp)
    # The two meanings of a sample offset inside a block (#2336): an event on a
    # sample the block plays, an edge that may be the boundary past its last.
    list(APPEND TEST_SOURCES engine/test_block_samples.cpp)
    # One rule for every instant (#2741): a note and an audio clip on one beat
    # start on one sample, at any block size.
    list(APPEND TEST_SOURCES engine/test_sample_rule.cpp)
    # The launcher's state machine (#2300): quantized launch and stop against
    # monotonic beats, and the split a block straddling one reports.
    list(APPEND TEST_SOURCES engine/test_launch_handle.cpp)
    # Which slot handles survive a publish (#2301): the plan is per track and a
    # handle is per slot, so the snapshot is what names them.
    list(APPEND TEST_SOURCES engine/test_launch_handle_lifetime.cpp)
    # The lane a launch arrives on (#2305): the block it lands in, the order it
    # keeps, and that it cannot be applied twice or reach a slot that has gone.
    list(APPEND TEST_SOURCES engine/test_launch_requests.cpp)
    list(APPEND TEST_SOURCES engine/test_launch_behaviour.cpp)
    # What a slot publishes about itself (#2303): the block's own reading,
    # rather than a UI polling the launcher a frame behind the audio.
    list(APPEND TEST_SOURCES engine/test_launch_tap.cpp)
    # What ends a slot's run and what starts next (#2304), and that a launch
    # the engine made reads out exactly as a clicked one does.
    list(APPEND TEST_SOURCES engine/test_follow_actions.cpp)
    # What the session played, placed from the launcher's own edges (#2464):
    # the beat a run began on, a scene as one event, and a run across a wrap.
    list(APPEND TEST_SOURCES engine/test_session_capture.cpp)
    list(APPEND TEST_SOURCES audio/test_click_generator.cpp)
    list(APPEND TEST_SOURCES audio/test_prefetch_stream.cpp)
    list(APPEND TEST_SOURCES audio/test_prefetch_delays.cpp)
    list(APPEND TEST_SOURCES audio/test_source_readers.cpp)
    list(APPEND TEST_SOURCES audio/test_streaming_audio_source.cpp)
    list(APPEND TEST_SOURCES audio/test_file_audio_source.cpp)
    list(APPEND TEST_SOURCES engine/test_offline_render.cpp)
    list(APPEND TEST_SOURCES engine/test_pcm_quantiser.cpp)
    list(APPEND TEST_SOURCES engine/test_audio_file_sink.cpp)
    # The vendored MP3 encoder builds and writes frames (#3032).
    list(APPEND TEST_SOURCES engine/test_lame_encoder.cpp)
    list(APPEND TEST_SOURCES engine/test_offline_render_model.cpp)
    list(APPEND TEST_SOURCES engine/test_track_freeze.cpp)
    list(APPEND TEST_SOURCES engine/test_stem_render.cpp)
    list(APPEND TEST_SOURCES engine/test_master_input_source.cpp)
    list(APPEND TEST_SOURCES engine/test_insert_capture_session.cpp)
    list(APPEND TEST_SOURCES engine/test_live_insert.cpp)
    # The master's recent audio, taken back by bars (#2311).
    list(APPEND TEST_SOURCES engine/test_capture_ring.cpp)
    # A track's loudness kept per pass the transport plays (#3502).
    list(APPEND TEST_SOURCES engine/test_measure_tap.cpp)
    # Its history past the ring, in a rolling file (#3052).
    list(APPEND TEST_SOURCES engine/test_capture_history.cpp)
    # What an armed or monitoring track hears (#2459): the callback's own
    # samples, its own piece of a split callback, and nothing between callbacks.
    list(APPEND TEST_SOURCES engine/test_live_input.cpp)
    # The write path a take goes to disk through (#2460): what it keeps, what
    # it refuses to overwrite, and what it says it lost.
    list(APPEND TEST_SOURCES engine/test_record_stream.cpp)
    # An arrangement audio take (#2461): where it starts against a declared
    # input latency and a count-in, how a loop splits it, and which pass plays.
    list(APPEND TEST_SOURCES engine/test_take_recorder.cpp)
    # A MIDI take (#2462): where an event lands, what a held note gets for a
    # length, and which pass owns one that crossed a wrap.
    list(APPEND TEST_SOURCES engine/test_midi_take_recorder.cpp)
    # The pass in flight, reported without a poll (#2463): its length off the
    # transport that stamped it, and its notes where the finished clip holds them.
    list(APPEND TEST_SOURCES engine/test_record_tap.cpp)
    # A key that has come to mean a different device (#2572): the store is
    # asked again for it, and the instance it replaces outlives the live plan.
    list(APPEND TEST_SOURCES engine/test_runtime_state_rebuild.cpp)
    # A take carried across a plan swap (#2465): what an unrelated edit does to
    # a recording in flight, and what the three that end one leave behind.
    list(APPEND TEST_SOURCES engine/test_take_across_swap.cpp)
    # A take of another track's output (#3632).
    list(APPEND TEST_SOURCES engine/test_take_from_track.cpp)
    # A take of the MIDI another track hands one (#3797).
    list(APPEND TEST_SOURCES engine/test_midi_take_from_track.cpp)
    list(APPEND TEST_SOURCES engine/test_clip_snapshot.cpp)
    list(APPEND TEST_SOURCES engine/test_clip_source_map.cpp)
    list(APPEND TEST_SOURCES engine/test_clip_tempo_engine_sequences.cpp)
    list(APPEND TEST_SOURCES engine/test_clip_voice.cpp)
    # The two edges of a voice (#2302): the step a start subtracts and the
    # one a stop carries down, which is what a section switch is made of.
    list(APPEND TEST_SOURCES engine/test_de_click.cpp)
    list(APPEND TEST_SOURCES engine/test_session_playback.cpp)
    list(APPEND TEST_SOURCES engine/test_clip_voice_pool.cpp)
    list(APPEND TEST_SOURCES engine/test_streaming_delays.cpp)
    list(APPEND TEST_SOURCES engine/test_clip_stretch.cpp)
    list(APPEND TEST_SOURCES engine/test_clip_warp.cpp)
    list(APPEND TEST_SOURCES midi/test_midi_clip_playback.cpp)
    list(APPEND TEST_SOURCES clips/test_editor_playhead_fold.cpp)
    list(APPEND TEST_SOURCES audio/test_groove_library.cpp
    audio/test_groove_store.cpp)
    list(APPEND TEST_SOURCES audio/test_transient_detector.cpp)
    list(APPEND TEST_SOURCES audio/test_source_loop_info.cpp)

    # The null-diff corpus (#2040). The comparator and the material it plays are
    # model-only and live here, where they can be tested against known-bad pairs
    # on their own; the two legs and the runner need a te::Edit and so live in
    # magda_juce_tests.
    list(APPEND TEST_SOURCES NullDiffMaterial.cpp)
    list(APPEND TEST_SOURCES NullDiffCompare.cpp)
    list(APPEND TEST_SOURCES NullDiffCorpus.cpp)
    list(APPEND TEST_SOURCES NullDiffHostedPlugin.cpp)
    list(APPEND TEST_SOURCES NullDiffNativeLeg.cpp)
    list(APPEND TEST_SOURCES engine/test_null_diff_compare.cpp)
    list(APPEND TEST_SOURCES engine/test_null_diff_corpus.cpp)
    list(APPEND TEST_SOURCES engine/test_launch_first_hit_probe.cpp)
    list(APPEND TEST_SOURCES engine/test_null_diff_native_leg.cpp)

    # The .mgd fixture rig (#2173): a real project turned into a case. Model
    # only, like the corpus beside it -- the load produces model values and this
    # slice renders nothing, so neither leg is involved.
    list(APPEND TEST_SOURCES MgdFixture.cpp)
    list(APPEND TEST_SOURCES MgdFixtures.cpp)
    list(APPEND TEST_SOURCES engine/test_mgd_fixture_rig.cpp)

    # What the legacy projects would cost as render cases (#2081). A survey
    # rather than a corpus: it declares no tier and asserts no residual, and
    # reports what stands between each project and being a case.
    list(APPEND TEST_SOURCES engine/test_real_project_survey.cpp)

    # The default Faust synth patch, compiled and played through libfaust (#2237).
    list(APPEND TEST_SOURCES dsp/test_faust_default_synth_patch.cpp)
    list(APPEND TEST_SOURCES dsp/test_faust_initial_smoothing.cpp)
    list(APPEND TEST_SOURCES dsp/test_faust_factory_cache.cpp)
    list(APPEND TEST_SOURCES dsp/test_faust_syntax_errors.cpp)
    list(APPEND TEST_SOURCES devices/test_device_patch_loads.cpp)

    # The device layer under the engine (#2174): the app's own catalogs asked
    # for a Device op's device, and a shipped device rendered through the
    # adapter. The engine's half alone -- what the two hosts do with one device
    # is the corpus's question, in magda_juce_tests.
    list(APPEND TEST_SOURCES engine/test_engine_device_layer.cpp)
    list(APPEND TEST_SOURCES engine/test_device_state_native.cpp)
    list(APPEND TEST_SOURCES devices/test_gain_envelope_triggers.cpp)
    list(APPEND TEST_SOURCES devices/test_convolution_device.cpp)
    list(APPEND TEST_SOURCES devices/test_monitor_correction.cpp)
    list(APPEND TEST_SOURCES devices/test_device_param_schema_native.cpp)
    list(APPEND TEST_SOURCES dsp/test_faust_instrument_voice_modes.cpp)
    list(APPEND TEST_SOURCES dsp/test_faust_instrument_tempo.cpp)
    list(APPEND TEST_SOURCES dsp/test_faust_sidechain.cpp)
    list(APPEND TEST_SOURCES dsp/test_filter_spectrum_taps.cpp)
    list(APPEND TEST_SOURCES dsp/test_multiband_upward.cpp)
    list(APPEND TEST_SOURCES dsp/test_transient.cpp)
    list(APPEND TEST_SOURCES dsp/test_eq_slopes.cpp)
    list(APPEND TEST_SOURCES dsp/test_device_readings.cpp)
    # The shared oversampling wrapper for compiled effects (#2276)
    list(APPEND TEST_SOURCES dsp/test_compiled_oversampling.cpp)
    list(APPEND TEST_SOURCES ui/test_magda_alert_window.cpp)
    list(APPEND TEST_SOURCES devices/test_mutable_add_not_replace.cpp)
    list(APPEND TEST_SOURCES devices/test_sampler_relocate.cpp)

    # An external plugin under a Device op (#2241): the adapter over
    # juce::AudioPluginInstance, against a plugin written in the test rather
    # than one that happens to be installed. What a real plugin is for is the
    # corpus (#2175), where the engine runs the same one.
    list(APPEND TEST_SOURCES engine/test_engine_external_device.cpp)

    # Who an asynchronous plugin load belongs to (#2261): the runtime-owned
    # assignment the adapter above checks before it completes one.
    list(APPEND TEST_SOURCES engine/test_plugin_assignments.cpp)
    list(APPEND TEST_SOURCES engine/test_control_executor.cpp)

    # The block-size invariance gate (#2078). Model-only for the same reason the
    # native leg is: the claim is the native engine's alone. In CI rather than in a nightly, because
    # a gate that runs after the merge is a report rather than a gate.
    list(APPEND TEST_SOURCES engine/test_null_diff_block_size.cpp)

    # The DAWproject cross-check (#2080). Native against native: each corpus
    # project is exported, reimported, and required to compile to the same plan
    # and render to the same samples. Model-only because both sides are the
    # native engine and the export path is plain serialization.
    list(APPEND TEST_SOURCES DawProjectRoundTrip.cpp)
    list(APPEND TEST_SOURCES engine/test_dawproject_round_trip.cpp)

# The Catch2 tests build into one executable per area of this tree (#3718): as one binary, the
# Windows Debug PDB passed the linker's 4 GB limit, and every change relinked all of it.
set(MAGDA_TEST_AREAS engine device daw ui api extension)
set(MAGDA_TEST_AREA_DIRS_engine engine)
set(MAGDA_TEST_AREA_DIRS_device devices dsp)
set(MAGDA_TEST_AREA_DIRS_daw audio automation clips core media midi project routing utilities)
set(MAGDA_TEST_AREA_DIRS_ui ui)
set(MAGDA_TEST_AREA_DIRS_api agents controllers integration remote)
set(MAGDA_TEST_AREA_DIRS_extension extensions)

# A source goes to the area of its directory; the fixtures at this level and the app sources
# go to the support library.
set(_magda_test_support_sources)
foreach(_source IN LISTS TEST_SOURCES)
    if(_source MATCHES "^\\.\\./" OR NOT _source MATCHES "/")
        list(APPEND _magda_test_support_sources ${_source})
        continue()
    endif()
    string(REGEX REPLACE "/.*" "" _dir "${_source}")
    set(_area)
    foreach(_candidate IN LISTS MAGDA_TEST_AREAS)
        if(_dir IN_LIST MAGDA_TEST_AREA_DIRS_${_candidate})
            set(_area ${_candidate})
        endif()
    endforeach()
    if(NOT _area)
        message(FATAL_ERROR "tests/${_dir}/ has no test executable: add it to an area in MAGDA_TEST_AREA_DIRS_*")
    endif()
    list(APPEND _magda_test_sources_${_area} ${_source})
endforeach()
get_property(_magda_extension_tests GLOBAL PROPERTY MAGDA_EXTENSION_TEST_SOURCES)
list(APPEND _magda_test_sources_extension ${_magda_extension_tests})

# A define cannot carry ';', so the list goes in '|'-separated (ParamSchemaFiles.hpp).
get_property(_magda_extension_schemas GLOBAL PROPERTY MAGDA_EXTENSION_PARAM_SCHEMA_FILES)
list(JOIN _magda_extension_schemas "|" MAGDA_EXTENSION_PARAM_SCHEMA_FILES)

# What every test executable and the support library compile and link with.
add_library(magda_test_settings INTERFACE)
target_link_libraries(magda_test_settings
    INTERFACE
    magda_daw
    magda_agents
    magda_scripting
    Catch2::Catch2
    # Faust runtime headers + the backend selection, so dsp/test_faust_backend.cpp
    # resolves to the same factory the app was built with.
    magda_faust_backend
    # cpp-httplib ships both an HTTP and a WebSocket client, so the transport
    # tests in remote/test_remote_websocket_server.cpp and remote/test_remote_mcp_server.cpp
    # drive real sockets without a test-only dependency. magda_daw links it
    # PRIVATE, so this target needs its own.
    httplib::httplib
    # JUCE (core + gui_basics) comes transitively from magda_daw, compiled once
    # there; direct links would recompile the JUCE stack into this target.
    magda_engine
    magda_engine_devices
    magda_engine_host
    # libmp3lame's own API, which test_lame_encoder.cpp calls directly (#3032).
    magda::mp3lame
)

target_include_directories(magda_test_settings
    INTERFACE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/components/chain
    # Test sources live in category subdirectories; shared fixtures/mocks stay
    # at tests/ root, so quote-includes of them need this on the search path.
    ${CMAKE_CURRENT_SOURCE_DIR}
    # The SDK's curve corpus and golden hashes (support/Curve*.hpp).
    ${CMAKE_SOURCE_DIR}/third_party/magda-sdk/tests
)
target_include_directories(magda_test_settings SYSTEM INTERFACE
    ${CMAKE_SOURCE_DIR}/third_party/signalsmith-stretch)

# Paths for the exploratory mix-analysis harness (hidden [.] tests): the repo
# root (to load .env) and the gitignored audio fixtures dir.
target_compile_definitions(magda_test_settings
    INTERFACE
    MAGDA_REPO_ROOT="${CMAKE_SOURCE_DIR}"
    MAGDA_AUDIO_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/audio"
    # Plan goldens (#2076) live in the source tree, so an intended change to
    # the compiler shows up as a reviewable diff rather than a rewritten
    # build artefact.
    MAGDA_PLAN_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tests/goldens/plan"
    # Friend access for agents/test_llama_model_manager.cpp. The define also happens to
    # arrive transitively via magda_daw's INTERFACE re-export of its own
    # COMPILE_DEFINITIONS; set it explicitly so this target does not depend on
    # that re-export staying broad.
    MAGDA_ENABLE_TEST_HOOKS=1
    # The legacy corpus (#2079) and the frozen device parameter order it checks
    # saved indices against (#1887). Both live in the source tree: the corpus is
    # real user files that must never be regenerated, and an intended change to
    # the frozen order has to show up as a reviewable diff.
    MAGDA_LEGACY_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/corpus/legacy"
    # The root the .mgd fixtures name a file under (#2173). One level above the
    # legacy corpus rather than inside it, because a fixture can be a legacy
    # project reused or one saved for the render corpus, and where it lives is
    # part of what a manifest says.
    MAGDA_TEST_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/corpus"
    MAGDA_SMOKE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/smoke"
    MAGDA_DEVICE_PARAM_SCHEMA_FILE="${CMAKE_CURRENT_SOURCE_DIR}/device_param_schema.txt"
    MAGDA_EXTENSION_PARAM_SCHEMA_FILES="${MAGDA_EXTENSION_PARAM_SCHEMA_FILES}"
    # Where the bundled runtime patches and the Faust standard library are, for
    # the test that compiles the default synth (#2237). Read from the source
    # tree rather than from the staged copy beside the binary: the patch is what
    # is under test, and a test that read the staged copy would pass on a stale
    # one.
    MAGDA_FAUST_RUNTIME_DSP_DIR="${CMAKE_SOURCE_DIR}/magda/daw/audio/faust_dsp/runtime"
    MAGDA_FAUST_LIBRARIES_DIR="${CMAKE_SOURCE_DIR}/third_party/faust/libraries"
    MAGDA_FAUST_DSP_DIR="${CMAKE_SOURCE_DIR}/magda/daw/audio/faust_dsp"
)

# Linked whole into every executable: these work by being there, and nothing calls them.
add_library(magda_test_always OBJECT
    # A debug-CRT dialog blocks a headless run until the CI job times out,
    # hiding the diagnostic that caused it.
    windows_no_dialogs.cpp
    # Keeps test runs out of the developer's real config.json;
    # project/test_config_path_redirect.cpp proves it took.
    TestConfigRedirect.cpp
    # Counts every allocation in the binary, for the engine's no-allocation checks.
    AllocationWatch.cpp
)
target_link_libraries(magda_test_always PUBLIC magda_test_settings)

# The fixtures, harnesses and app sources the tests call: each executable links what it uses.
add_library(magda_test_support STATIC ${_magda_test_support_sources})
target_link_libraries(magda_test_support PUBLIC magda_test_settings)

# Copies what a test executable loads beside it, before discovery runs it: the Faust standard
# library (#2081), so a saved Faust device's import("stdfaust.lib") resolves, and on Windows
# the DLLs the loader would otherwise take from PATH.
function(magda_stage_test_runtime target)
    set(_files)
    set(_dirs)
    if(WIN32)
        set(_files "$<TARGET_RUNTIME_DLLS:${target}>")
        # Pinned ONNX Runtime: a stray system copy on PATH makes GetApi() return null.
        if(MAGDA_HAVE_CLAP)
            string(APPEND _files ";${ONNXRUNTIME_LIB_DIR}/onnxruntime.dll"
                ";${ONNXRUNTIME_LIB_DIR}/onnxruntime_providers_shared.dll")
        endif()
    endif()
    # llama.cpp is shared here.
    if(MAGDA_LLAMA_RUNTIME_DIR)
        set(_dirs "${MAGDA_LLAMA_RUNTIME_DIR}")
    endif()
    # In a file rather than on the command line: Windows runs the step through cmd.exe, whose
    # nested quoting no list separator survives.
    set(_lists "${CMAKE_CURRENT_BINARY_DIR}/${target}_runtime.cmake")
    file(GENERATE OUTPUT "${_lists}" CONTENT
        "set(FILES [==[${_files}]==])
set(DIRS [==[${_dirs}]==])
set(FAUST_DIRS [==[${CMAKE_SOURCE_DIR}/third_party/faust/libraries;${MAGDA_FAUST_LIB_DIR}]==])
")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            "-DDEST=$<TARGET_FILE_DIR:${target}>"
            "-DLISTS=${_lists}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/StageTestRuntime.cmake"
        COMMENT "Staging the runtime beside ${target}"
        VERBATIM)
endfunction()

include(Catch)
set(MAGDA_TEST_EXECUTABLES)
set(_magda_test_executable_names)
foreach(_area IN LISTS MAGDA_TEST_AREAS)
    set(_target magda_${_area}_tests)
    add_executable(${_target} ${_magda_test_sources_${_area}})
    # Every executable runs against the app as it ships, extensions' devices included.
    get_property(_magda_extension_targets GLOBAL PROPERTY MAGDA_EXTENSION_TARGETS)
    foreach(_extension IN LISTS _magda_extension_targets)
        target_link_libraries(${_target} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,${_extension}>")
    endforeach()
    # GNU ld reads archives once, in order: the support library after the extensions that call
    # its app sources, and the libraries named directly so magda_daw precedes and follows
    # magda_engine_host, which each call into the other.
    get_target_property(_magda_test_libraries magda_test_settings INTERFACE_LINK_LIBRARIES)
    target_link_libraries(${_target} PRIVATE
        magda_test_always magda_test_support Catch2::Catch2WithMain ${_magda_test_libraries})
    # Before discovery, which runs the executable and is the later POST_BUILD step.
    magda_stage_test_runtime(${_target})
    catch_discover_tests(${_target})
    add_test(NAME ${_target} COMMAND ${_target})
    list(APPEND MAGDA_TEST_EXECUTABLES ${_target})
    string(APPEND _magda_test_executable_names "$<TARGET_FILE_NAME:${_target}>\n")
endforeach()

# remote/test_remote_mcp_bridge.cpp forks the real bridge binary: the thing it
# verifies is the process boundary, so there is nothing to link. Taking the
# path from the target rather than reconstructing it keeps the test pointed
# at the binary this build produced.
target_compile_definitions(magda_api_tests PRIVATE
    MAGDA_MCP_BRIDGE_BINARY="$<TARGET_FILE:magda_mcp_bridge>")
# The bridge is exec'd, not linked, so nothing in the link graph would build it.
add_dependencies(magda_api_tests magda_mcp_bridge)

# Builds them all; scripts/run-tests.sh runs each executable the list names.
add_custom_target(magda_tests)
add_dependencies(magda_tests ${MAGDA_TEST_EXECUTABLES})
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/magda_test_executables.txt"
    CONTENT "${_magda_test_executable_names}")

# Selects the stub's test in agents/test_llama_model_manager.cpp (#3235).
if(NOT MAGDA_LOCAL_LLM)
    set_source_files_properties(agents/test_llama_model_manager.cpp
        PROPERTIES COMPILE_DEFINITIONS MAGDA_NO_LOCAL_LLM=1)
endif()

add_test(
    NAME magda_cli_headless_e2e
    COMMAND ${CMAKE_COMMAND}
        -DMAGDA_CLI=$<TARGET_FILE:magda_cli>
        -DMAGDA_CLI_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/magda_cli_headless_e2e
        -P ${CMAKE_CURRENT_SOURCE_DIR}/magda_cli_headless_e2e.cmake
)

# The shared transport facade must compile and run without JUCE or TE (#2918).
add_executable(magda_transport_api_tests
    remote/test_transport_api_engine_state.cpp
    ../magda/daw/api/transport_api_live.cpp
)
target_compile_features(magda_transport_api_tests PRIVATE cxx_std_23)
target_include_directories(magda_transport_api_tests PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(magda_transport_api_tests PRIVATE Catch2::Catch2WithMain)
add_test(NAME transport_api_native COMMAND magda_transport_api_tests)

# This restore boundary must keep building without the Tracktion-linked DAW (#2919).
add_executable(magda_saved_state_tests
    devices/test_saved_device_state.cpp
    project/test_project_version_migration.cpp
    ../magda/daw/core/DeviceState.cpp
    ../magda/daw/audio/plugins/InternalPluginRegistry.cpp
    ../magda/daw/audio/plugins/DeviceStateDocument.cpp
    ../magda/daw/audio/plugins/SavedDeviceState.cpp
)
target_compile_features(magda_saved_state_tests PRIVATE cxx_std_23)
target_include_directories(magda_saved_state_tests PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/magda/daw
    ${CMAKE_SOURCE_DIR}/magda/daw/audio
)
target_compile_definitions(magda_saved_state_tests PRIVATE JUCE_USE_CURL=0)
target_link_libraries(magda_saved_state_tests PRIVATE
    Catch2::Catch2WithMain
    magda::sdk_core
    juce::juce_core
    juce::juce_events
    juce::juce_data_structures
    juce::juce_audio_basics
)
add_test(NAME saved_device_state_native COMMAND magda_saved_state_tests)

# A real ARA plugin for the host-side ARA tests (#1579): plays its regions' source back
# unchanged, so a render equal to the file proves the document and the host's reads.
juce_add_plugin(magda_ara_identity_fixture
    PRODUCT_NAME "MAGDA ARA Identity"
    COMPANY_NAME "Conceptual Machines"
    BUNDLE_ID com.conceptualmachines.magda.araidentity
    COMPANY_WEBSITE "https://github.com/Conceptual-Machines/magda-core"
    PLUGIN_MANUFACTURER_CODE Cmgd
    PLUGIN_CODE Mara
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_ARA_EFFECT TRUE
    FORMATS VST3
    VST3_AUTO_MANIFEST FALSE)
target_sources(magda_ara_identity_fixture PRIVATE fixtures/ara_identity/AraIdentityPlugin.cpp)
target_compile_definitions(magda_ara_identity_fixture PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(magda_ara_identity_fixture PRIVATE juce::juce_audio_processors juce::juce_audio_formats)

# JUCE Unit Test Console Application
juce_add_console_app(magda_juce_tests
    VERSION "${MAGDA_BUNDLE_VERSION}"
    COMPANY_NAME "Conceptual Machines"
    PRODUCT_NAME "Magda JUCE Tests"
    # Pin a space-free bundle ID; the company name alone would derive
    # 'com.Conceptual Machines.magda_juce_tests', which JUCE rejects.
    BUNDLE_ID "com.MAGDA.MagdaJuceTests"
)

# Add JUCE test sources
target_sources(magda_juce_tests PRIVATE
    juce_tests_main.cpp
    plugins/test_debug_plugin_hosting_juce.cpp
    windows_no_dialogs.cpp
    utilities/test_zoom_simple.cpp
    engine/test_assertion_watch_juce.cpp
    midi/test_midi_recording_juce.cpp
    routing/test_remote_routing_engine_conformance_juce.cpp
    # Hardware output selections must reach the TE wave output devices (#2264)
    ../magda/daw/ui/components/mixer/RoutingSelector.cpp
    ../magda/daw/ui/components/mixer/HardwareInputLevels.cpp
    # A track's MIDI Out selector shows its own route only (#2209)
    ui/test_midi_out_selector_juce.cpp
    # The master's output selector lists device pairs only (#3424)
    ui/test_master_output_selector_juce.cpp
    # The mixer's Monitor Correction bypass, and the device's faceplate (#3831)
    ui/test_monitor_correction_ui_juce.cpp
    ../magda/daw/ui/components/mixer/MonitorCorrectionButton.cpp
    ../magda/daw/ui/components/chain/custom_ui/MonitorCorrectionUI.cpp
    ../magda/daw/ui/components/chain/slot/DeviceFaceplateRegistry.cpp
    # A drag of the Sampler's markers reaches every sample (#3893)
    ui/test_sampler_markers_juce.cpp
    ui/test_sampler_zone_cells_juce.cpp
    ../magda/daw/ui/components/chain/custom_ui/SamplerEnvelopeView.cpp
    ../magda/daw/ui/components/chain/custom_ui/SamplerUI.cpp
    ../magda/daw/ui/components/chain/custom_ui/SamplerWaveformPane.cpp
    ../magda/daw/ui/components/chain/custom_ui/SamplerZoneEditor.cpp
    ../magda/daw/ui/components/chain/custom_ui/SamplerZoneList.cpp
    ../magda/daw/ui/components/chain/custom_ui/SamplerZoneRow.cpp
    ../magda/daw/ui/components/chain/custom_ui/SequencerFaceplate.cpp
    ../magda/daw/ui/components/chain/ZoneBar.cpp
    ../magda/daw/ui/components/common/SegmentedChoice.cpp
    # The audio editor's grid is its clip's, not the arrangement's (#3694)
    ui/test_waveform_editor_grid_juce.cpp
    ../magda/daw/ui/panels/content/WaveformEditorContent.cpp
    ../magda/daw/ui/components/common/EditorRail.cpp
    ../magda/daw/ui/components/timeline/ZoomScrollBar.cpp
    # OSC control surfaces (issue #1757): a live receive thread and real packets
    controllers/test_osc_service_juce.cpp
    # pluginState v1 -> v2 over the legacy corpus (#2079). Here rather than in
    # magda_daw_tests because the conversion reads the values off a live plugin.
    # One device, one discontinuity, both adapters (#2418).
    devices/test_device_panic_flag_juce.cpp
    # Where each adapter puts an input event, and the arp's answer to it (#2415).
    devices/test_arpeggiator_event_time_juce.cpp
    # The traffic the same device passes on rather than consumes (#2417).
    devices/test_device_midi_passthru_juce.cpp
    # The one suite from the old engine-level set that was already ported to
    # an app-owned service. It exercises no Tracktion object (#2556).
    midi/test_midi_bridge_note_events_juce.cpp
    integration/test_edit_stream_automation_juce.cpp
    integration/test_edit_stream_devices_juce.cpp
    integration/test_edit_stream_timeline_clips_juce.cpp
    integration/test_edit_stream_content_juce.cpp
    integration/test_edit_stream_media_juce.cpp
    integration/test_edit_stream_tracks_juce.cpp
    integration/test_remote_service_live_juce.cpp
    # Path-addressed racks/chains against the real TrackManager (issue #1993)
    integration/test_track_api_nested_racks_live_juce.cpp
    remote/test_remote_websocket_live_juce.cpp
    clips/test_clip_inspector_juce.cpp
    clips/test_multi_clip_resize_preview_juce.cpp
    clips/test_clip_volume_handle_juce.cpp
    clips/test_move_range_tools_juce.cpp
    clips/test_drag_snap_bypass_juce.cpp
    clips/test_clip_paint_juce.cpp
    # The clip span decides what plays, not which notes the piano roll shows.
    ui/test_piano_roll_notes_outside_clip_juce.cpp
    ui/test_piano_roll_channels_juce.cpp
    # The piano roll builds into magda_daw_app, so this target needs it directly.
    ../magda/daw/ui/components/pianoroll/PianoRollGridComponent.cpp
    ../magda/daw/ui/components/pianoroll/PianoRollChannels.cpp
    ../magda/daw/ui/components/pianoroll/NoteComponent.cpp
    ../magda/daw/ui/components/pianoroll/PitchFoldMap.cpp
    ../magda/daw/ui/components/pianoroll/MidiEditTool.cpp
    ../magda/daw/ui/components/pianoroll/MidiEditorKey.cpp
    ../magda/daw/ui/components/common/NoteSlicePopup.cpp
    clips/test_clip_nudge_juce.cpp
    clips/test_clip_drag_targets_juce.cpp
    clips/test_clip_drop_stack_order_juce.cpp
    # A .mid dropped on the chord track arrives as chords
    ui/test_chord_track_file_drop_juce.cpp
    # Clips from dropped files land at the beat and on the track given (#3477)
    ui/test_clip_file_import_juce.cpp
    # Mods and macros panels and folded inspector sections start hidden
    ui/test_panel_defaults_juce.cpp
    ui/test_panel_content_host_juce.cpp
    # Files dropped straight onto a Drum Grid track (#2172)
    ui/test_drum_grid_file_drop_juce.cpp
    # Dragging a drum note's edge commits what the drag previews
    ui/test_drum_grid_note_resize_juce.cpp
    ../magda/daw/ui/panels/content/DrumGridClipContent.cpp
    ../magda/daw/ui/panels/content/MidiEditorContent.cpp
    ../magda/daw/ui/components/pianoroll/CCLaneComponent.cpp
    ../magda/daw/ui/components/pianoroll/MidiDrawerComponent.cpp
    ../magda/daw/ui/components/pianoroll/MidiTakeLanesComponent.cpp
    ../magda/daw/ui/components/pianoroll/NoteExpressionLaneComponent.cpp
    ../magda/daw/ui/components/pianoroll/ProgramChangeLaneComponent.cpp
    ../magda/daw/ui/components/pianoroll/ArticulationLaneComponent.cpp
    ../magda/daw/ui/components/pianoroll/VelocityLaneComponent.cpp
    ../magda/daw/ui/components/common/EditorRail.cpp
    ui/test_multiband_curve_view_juce.cpp
    # A released curve point outlives the rebuild its move commits
    ui/test_curve_editor_rebuild_juce.cpp
    ui/test_time_bend_editor_layout_juce.cpp
    # The transport layout against the widths the shipped fonts really produce
    # (#2071). Needs a graphics context, so it lives here rather than in
    # magda_ui_tests, which asserts the same layout as pure arithmetic.
    # Position fields before bar 1 read 0, -1, ... (#3651)
    ui/test_bars_beats_label_juce.cpp
    ui/test_transport_layout_juce.cpp
    ../magda/daw/ui/panels/TransportLayout.cpp
    ../magda/daw/ui/panels/TransportTextWidths.cpp
    # Keep test runs out of the developer's real config.json (see the copy in
    # magda_test_always): RemoteApiHost persists grants via Config::save(). The guard
    # test is duplicated per target because each uses its own framework.
    TestConfigRedirect.cpp
    project/test_config_path_redirect_juce.cpp
    project/test_view_zoom_persistence_juce.cpp
    # Boolean param cells follow value-only refreshes (#2072 follow-up).
    # ParamSlotComponent builds into magda_daw_app, so the test target needs it
    # and the param helpers it calls into compiled in directly.
    ui/test_param_slot_boolean_sync_juce.cpp
    ui/test_device_icon_style_juce.cpp
    ui/test_track_role_icons_juce.cpp
    ui/test_expanded_faceplate_juce.cpp
    # A discrete cell's dropdown must not write the parameter on rebuild, and
    # must map an external plugin's TE-native value onto its choices.
    ui/test_param_slot_discrete_combo_juce.cpp
    # Choice buttons stack when their labels don't fit across the cell (#3643).
    ui/test_param_slot_stacked_choices_juce.cpp
    ../magda/daw/ui/components/chain/params/ParamControlStyle.cpp
    ../magda/daw/ui/components/chain/params/ParamSlotComponent.cpp
    ../magda/daw/ui/components/chain/params/ParamWidgetSetup.cpp
    ../magda/daw/ui/components/chain/params/ParamLinkResolver.cpp
    ../magda/daw/ui/components/chain/params/ParamLinksPopover.cpp
    ../magda/daw/ui/components/chain/params/ParamLinkMenu.cpp
    ../magda/daw/ui/components/chain/params/ModulationBakeAction.cpp
    ../magda/daw/ui/components/chain/params/ParamModulationPainter.cpp
    ../magda/daw/ui/components/common/GridOverlayComponent.cpp
    ui/test_timeline_extreme_zoom_paint_juce.cpp
    ui/test_time_signature_grid_juce.cpp
    ui/test_repaint_invariance_juce.cpp
    ui/test_arrange_beat_native_juce.cpp
    # The lane header's value axis: eight label sources picked by scale and
    # target, and nothing else in either suite paints a lane header.
    automation/test_automation_grid_ticks_juce.cpp
    ../magda/daw/ui/components/automation/AutomationLaneHeader.cpp
    ui/test_runtime_theme_juce.cpp
    ui/test_ui_font_juce.cpp
    ui/test_track_swatch_juce.cpp
    ui/test_user_theme_juce.cpp
    ui/test_syntax_highlighting_juce.cpp
    ../magda/daw/ui/code/SyntaxTheme.cpp
    ../magda/daw/ui/code/DSLTokeniser.cpp
    ../magda/daw/ui/code/FaustTokeniser.cpp
    devices/test_device_gain_slider.cpp
    devices/test_level_meter.cpp
    # The piano roll ruler's lens area only zooms; its ticks take clicks and double-clicks
    ui/test_time_ruler_clicks_juce.cpp
    # Floating windows run unhandled keys as the app's shortcuts (#2964)
    ui/test_popout_window_shortcuts_juce.cpp
    ../magda/daw/ui/components/timeline/TimeRuler.cpp
    ../magda/daw/ui/components/chain/compiled/CompiledMultibandCurveView.cpp
    ../magda/daw/ui/components/chain/layout/DeviceShellPainter.cpp
    ../magda/daw/ui/components/chain/layout/VariationCells.cpp
    ../magda/daw/ui/dialogs/ParameterConfigDialog.cpp
    ../magda/daw/ui/dialogs/ArticulationSetDialog.cpp
    ../magda/daw/ui/panels/content/inspector/InspectorSectionMenu.cpp
    ../magda/daw/ui/panels/content/inspector/clip/ClipInspectorInit.cpp
    ../magda/daw/ui/panels/content/inspector/clip/ClipInspectorSections.cpp
    ../magda/daw/ui/panels/content/inspector/clip/ClipInspectorLifecycle.cpp
    ../magda/daw/ui/panels/content/inspector/clip/ClipInspectorLayout.cpp
    ../magda/daw/ui/panels/content/inspector/clip/ClipInspectorSelection.cpp
    ../magda/daw/ui/panels/content/inspector/clip/ClipInspectorState.cpp
    ../magda/daw/ui/panels/content/inspector/clip/sections/ChordProgressionSection.cpp
    ../magda/daw/ui/panels/content/inspector/clip/sections/ClipFadesSection.cpp
    ../magda/daw/ui/panels/content/inspector/clip/sections/ClipLabelsSection.cpp
    ../magda/daw/ui/panels/content/inspector/clip/sections/ClipTakesSection.cpp
    ../magda/daw/ui/panels/content/inspector/clip/sections/ClipTimeBendSection.cpp
    ../magda/daw/ui/components/common/TimeBendEditor.cpp
    ../magda/daw/ui/components/common/ClipTimeBendView.cpp
    ../magda/daw/ui/components/common/LinkableTextSlider.cpp
    ../magda/daw/ui/components/clips/ClipComponent.cpp
    ../magda/daw/ui/components/clips/ClipEnvelopeOverlay.cpp
    ../magda/daw/ui/components/clips/ClipNotePainter.cpp
    ../magda/daw/ui/components/tracks/TrackContentPanel.cpp
    ../magda/daw/ui/components/tracks/FileDropImport.cpp
    ../magda/daw/ui/components/tracks/TrackContentPanelClipDrag.cpp
    ../magda/daw/ui/components/automation/AutomationLaneComponent.cpp
    ../magda/daw/ui/components/automation/AutomationCurveEditor.cpp
    ../magda/daw/ui/components/common/curve/CurveEditorBase.cpp
    ../magda/daw/ui/components/common/curve/CurvePointComponent.cpp
    ../magda/daw/ui/components/common/curve/CurveBezierHandle.cpp
    ../magda/daw/ui/components/common/curve/CurveTensionHandle.cpp
    ../magda/daw/ui/components/automation/AutomationClipComponent.cpp
    ../magda/daw/ui/components/automation/AutomationMenu.cpp
    ../magda/daw/ui/components/automation/PinnedAutomationLanes.cpp
    ui/test_pinned_automation_lanes_juce.cpp
    ../magda/daw/ui/components/waveform/ClipWaveformPainter.cpp
    ../magda/daw/ui/components/common/Toast.cpp
    ../magda/daw/ui/components/common/TrackRoleIcon.cpp
    ../magda/daw/ui/dialogs/settings/SettingsLink.cpp
    ../magda/daw/ui/interaction/ArrangementCursorMap.cpp
    ../magda/daw/ui/panels/state/PanelController.cpp
    # PanelController persists its tab layout by content-type id, which lives here
    ../magda/daw/ui/panels/content/PanelContent.cpp
    ../magda/daw/ui/components/common/BarsBeatsTicksLabel.cpp
    ../magda/daw/ui/components/common/ValueLabelControl.cpp
    ../magda/daw/ui/components/common/DraggableValueLabel.cpp
    ../magda/daw/ui/components/common/SvgButton.cpp
    ../magda/daw/ui/components/common/PresetSelector.cpp
    ../magda/daw/ui/components/common/EditTool.cpp
    ../magda/daw/ui/components/common/InternalFileDrag.cpp
    ../magda/daw/ui/themes/CursorManager.cpp
    ../magda/daw/ui/themes/FontManager.cpp
    ../magda/daw/ui/components/common/MagdaAlertWindow.cpp
    ui/test_arrangement_row_alignment_juce.cpp
    ui/test_view_mode_rebuild_juce.cpp
    ui/test_track_row_extensions_juce.cpp
    ui/test_gain_envelope_editor_juce.cpp
    ui/test_edit_tool_keys_juce.cpp
    # timeline.image draws the arrangement with the clip painters (#3699).
    ui/test_timeline_image_juce.cpp
    ../magda/daw/ui/components/timeline/TimelineImage.cpp
    # clips.waveformImage and clips.spectrogramImage draw one audio clip (#3750).
    ui/test_clip_image_juce.cpp
    ../magda/daw/ui/components/timeline/ClipImage.cpp
    ../magda/daw/ui/components/waveform/WaveformGridComponent.cpp
    ../magda/daw/ui/components/waveform/WaveformGridLabels.cpp
    ../magda/daw/ui/components/waveform/GainEnvelopeEditor.cpp
    ui/test_arrangement_vertical_scroll_juce.cpp
    agents/test_chord_progression_converter_juce.cpp
    ui/test_audio_driver_type_selection_juce.cpp
    # AudioIOService opening only the channels asked for (#2746)
    audio/test_audio_io_service_juce.cpp
    # Audio Settings' Active MIDI inputs, saved in Config
    audio/test_active_midi_inputs_juce.cpp
    ../magda/daw/ui/components/chain/slot/StepSequencerClipExport.cpp
    # The focused-panel outline (#3157)
    ui/test_panel_focus_tracker_juce.cpp
    ui/test_preset_selector_juce.cpp
    ../magda/daw/ui/panels/PanelFocusTracker.cpp
    ../magda/daw/ui/themes/FocusHighlight.cpp
)

# Native waveform expectations and host integration regressions.
    target_sources(magda_juce_tests PRIVATE
        plugins/test_debug_plugin_native_juce.cpp
        NullDiffMaterial.cpp
        NullDiffCompare.cpp
        NullDiffCorpus.cpp
        NullDiffHostedPlugin.cpp
        NullDiffNativeLeg.cpp
        engine/test_null_diff_juce.cpp

        # What the app hands the engine at runtime (#2551). Here rather than in
        # magda_engine_tests because it reads TrackManager and ClipManager, and those
        # are the singletons a running MAGDA keeps its model in.
        engine/test_engine_host_publish_juce.cpp
        engine/test_engine_host_audio_input_juce.cpp
        engine/test_engine_host_hardware_outputs_juce.cpp
        # The native pass that records hardware inserts for a render (#2279)
        engine/test_engine_insert_capture_juce.cpp
        engine/test_engine_host_midi_recording_juce.cpp
        engine/test_engine_host_session_capture_juce.cpp

        # Export, bounce and analysis renders on the native engine, read off disk (#2555).
        engine/test_engine_offline_render_juce.cpp

        # A freeze releasing the devices its file holds, and an unfreeze rebuilding them (#2067).
        engine/test_freeze_unload_juce.cpp

        # What the app's own engine answers with no Edit behind it (#2579).
        engine/test_magda_audio_engine_juce.cpp

        # The app driving the session launcher (#2552). Here for the same
        # reason the publish tests are: it reads the model's singletons.
        engine/test_slot_launcher_juce.cpp

        # A Session playhead and the timeline notification from the same UI timer tick.
        ../magda/daw/engine/PlaybackPositionTimer.cpp
        ../magda/daw/engine/ProcessCpuMeter.cpp
        engine/test_playback_position_timer_juce.cpp

        # The message-thread half of the control executor (#2581). Here because
        # magda_engine_tests has no message loop to run it on.
        engine/test_control_executor_juce.cpp

        # Which of a plugin's own edits reach the model (#2633). Same reason:
        # the report is queued from the callback and delivered on the loop.
        engine/test_hosted_parameter_edits_juce.cpp

        # Controllers, OSC and sound design use the native hosted parameter path (#2655).
        controllers/test_native_controller_parameters_juce.cpp

        # A host-side ARA document over a real ARA plugin (#1579).
        audio/test_ara_document_juce.cpp
        # An ARA plugin on a track playing that track's clips live (#1579).
        audio/test_ara_track_editing_juce.cpp
    )

# Link required libraries for JUCE tests
target_link_libraries(magda_juce_tests
    PRIVATE
    magda_daw
    # ClipComponent's context menu reaches the AI settings dialog, which lives
    # on the agents library.
    magda_agents
    # cpp-httplib's WebSocket client, for driving the transport against the live
    # facade in remote/test_remote_websocket_live_juce.cpp. magda_daw links it PRIVATE.
    httplib::httplib
    # JUCE (core/events/gui_basics) comes transitively from magda_daw, compiled
    # once there; direct links would recompile the JUCE stack into this target.
    # Linux: juce_gui_extra is pulled in transitively via magda_daw's
    # JUCE_MODULE_AVAILABLE flags (so its .cpp gets compiled into this
    # target). Its compilation requires GTK / WebKit headers - expose
    # the same pkgconfig deps the GUI app uses, plus curl.
    $<$<PLATFORM_ID:Linux>:juce::pkgconfig_JUCE_BROWSER_LINUX_DEPS>
    $<$<PLATFORM_ID:Linux>:juce::pkgconfig_JUCE_CURL_LINUX_DEPS>
)

# Native rendering and app host services.
    target_link_libraries(magda_juce_tests PRIVATE magda_engine magda_engine_devices
                          magda_engine_host)

add_dependencies(magda_juce_tests magda_ara_identity_fixture_VST3)
target_compile_definitions(magda_juce_tests PRIVATE
    MAGDA_ARA_IDENTITY_PLUGIN="$<GENEX_EVAL:$<TARGET_PROPERTY:magda_ara_identity_fixture_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>")

# The Faust standard library, beside the binary, as for the Catch2 tests (#2081), so a Faust device's
# imports resolve here. Staging it aborted the suite on Linux until libfaust's asserts went (#2238).
magda_stage_faust_libraries(magda_juce_tests)

target_compile_definitions(magda_juce_tests PRIVATE MAGDA_ENABLE_TEST_HOOKS=1
    # JUCE_LOG_ASSERTIONS is set on magda_daw instead, gated on MAGDA_BUILD_TESTS:
    # that is where Tracktion is compiled, and an assertion's logging is decided
    # where the macro expands rather than where the test that wants to read it
    # lives. Setting it here reaches nothing.
    # Frozen device parameter order (#1887) lives in the source tree so an
    # intentional change shows up as a reviewable diff.
    MAGDA_DEVICE_PARAM_SCHEMA_FILE="${CMAKE_CURRENT_SOURCE_DIR}/device_param_schema.txt"
    MAGDA_EXTENSION_PARAM_SCHEMA_FILES="${MAGDA_EXTENSION_PARAM_SCHEMA_FILES}"
    # The legacy corpus (#2079): the JUCE suite converts the pre-v2 device state
    # its projects carry, which needs a live plugin to read the values off.
    MAGDA_LEGACY_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/corpus/legacy"
    # The root the .mgd fixtures name a file under (#2173), for the real-project
    # corpus that renders them through both legs (#2081).
    MAGDA_TEST_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/corpus")

# Include directories for JUCE tests
target_include_directories(magda_juce_tests
    PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/magda/daw
    ${CMAKE_SOURCE_DIR}/magda/daw/ui
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/themes
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/code
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/panels
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/panels/state
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/panels/content
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/state
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/components
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/components/chain
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/components/common
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/components/common/curve
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/layout
    ${CMAKE_SOURCE_DIR}/magda/daw/ui/dialogs
    # Test sources live in category subdirectories; shared fixtures/mocks stay
    # at tests/ root, so quote-includes of them need this on the search path.
    ${CMAKE_CURRENT_SOURCE_DIR}
)

add_test(NAME multiband_curve_view_juce
         COMMAND magda_juce_tests "Multiband Curve View Tests")

add_test(NAME config_path_redirect_juce
         COMMAND magda_juce_tests "Config Path Redirect Tests")

add_test(NAME param_slot_boolean_sync_juce
         COMMAND magda_juce_tests "Param Slot Boolean Sync Tests")

add_test(NAME param_slot_discrete_combo_juce
         COMMAND magda_juce_tests "Param Slot Discrete Combo Tests")

add_test(NAME timeline_extreme_zoom_paint_juce
         COMMAND magda_juce_tests "Timeline Extreme Zoom Paint Tests")

add_test(NAME arrange_beat_native_juce
         COMMAND magda_juce_tests "Arrange Beat Native Tests")

add_test(NAME runtime_theme_juce
         COMMAND magda_juce_tests "Runtime Theme Tests")

# A VST3 that fails on request, loaded from the build tree by the hosting tests (#3155).
add_subdirectory(debug_plugin)
add_dependencies(magda_juce_tests magda_debug_plugin_VST3)
target_compile_definitions(magda_juce_tests PRIVATE
    MAGDA_DEBUG_PLUGIN_PATH="$<TARGET_GENEX_EVAL:magda_debug_plugin_VST3,$<TARGET_PROPERTY:magda_debug_plugin_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>")

add_test(NAME debug_plugin_hosting_juce
         COMMAND magda_juce_tests "Debug Plugin Hosting Tests")
add_test(NAME debug_plugin_native_juce
         COMMAND magda_juce_tests "Debug Plugin Native Engine Tests")

add_test(NAME user_theme_juce
         COMMAND magda_juce_tests "User Theme Tests")

add_test(NAME syntax_highlighting_juce
         COMMAND magda_juce_tests "Syntax Highlighting Tests")

# Native corpus, state/schema and convolution gates are discovered from Catch2.
add_test(NAME juce_unknown_suite_rejected
         COMMAND magda_juce_tests "__missing_suite__")
set_tests_properties(juce_unknown_suite_rejected PROPERTIES WILL_FAIL TRUE)

add_test(NAME trimmed_session_launch_juce
         COMMAND magda_juce_tests "Trimmed Session Launch")

add_test(NAME midi_bridge_note_events_juce
         COMMAND magda_juce_tests "MidiBridge Note Events Tests")

add_test(NAME chord_progression_converter_juce
         COMMAND magda_juce_tests "Chord Progression Converter Tests")

# Remote API against the live facade. Runs here rather than in magda_api_tests
# because executing an undoable command constructs ProjectManager through
# UndoableMutationScope, and its constructor starts a JUCE timer - which needs
# an initialised message system to be valid.
add_test(NAME remote_service_live_juce
         COMMAND magda_juce_tests "Remote Service Live")

add_test(NAME remote_websocket_live_juce
         COMMAND magda_juce_tests "Remote WebSocket Live")

add_test(NAME remote_routing_engine_conformance_juce
         COMMAND magda_juce_tests "Remote Routing Engine Conformance")

# The facade's path-addressed rack/chain surface against the real TrackManager.
add_test(NAME track_api_nested_racks_live_juce
         COMMAND magda_juce_tests "Track API Nested Racks Live")

# magda_juce_tests links magda_daw, which links ONNX Runtime. On Windows the
# loader only searches the exe's directory, the cwd, and PATH, so without a copy
# next to the test exe it resolves whatever stray onnxruntime.dll happens to be
# on the runner's PATH (a 1.17 system DLL on CI) instead of our pinned build.
# The version mismatch makes the C++ API's GetApi() return null and the first
# ORT call SIGSEGVs. Copy the pinned DLLs next to each test exe, mirroring the
# app bundle step in magda/daw/CMakeLists.txt.
if(MAGDA_HAVE_CLAP AND WIN32)
    foreach(test_target magda_juce_tests)
        add_custom_command(TARGET ${test_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${ONNXRUNTIME_LIB_DIR}/onnxruntime.dll"
                "${ONNXRUNTIME_LIB_DIR}/onnxruntime_providers_shared.dll"
                "$<TARGET_FILE_DIR:${test_target}>"
            COMMENT "Copying ONNX Runtime DLLs alongside ${test_target}")
    endforeach()
endif()

# magda_daw also links libxml2 (DAWproject validation), a DLL on Windows. Mirror
# the app's runtime-DLL copy so DawProjectValidator tests find libxml2.dll (+ its
# transitive deps) next to each test exe instead of faulting at load. Unlike the
# ONNX copy this is not gated on CLAP, since libxml2 is always linked.
if(WIN32)
    foreach(test_target magda_juce_tests)
        add_custom_command(TARGET ${test_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_RUNTIME_DLLS:${test_target}>"
                "$<TARGET_FILE_DIR:${test_target}>"
            COMMAND_EXPAND_LISTS
            COMMENT "Copying runtime DLLs (libxml2 + deps) alongside ${test_target}")
    endforeach()
endif()

if(MAGDA_LLAMA_RUNTIME_DIR)
    add_custom_command(TARGET magda_juce_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${MAGDA_LLAMA_RUNTIME_DIR}" "$<TARGET_FILE_DIR:magda_juce_tests>"
        COMMENT "Copying llama.cpp libraries and backends alongside magda_juce_tests")
endif()

# The portable devices through the SDK's C ABI (#2940). Its own binary: the module defines the
# ABI's device list.
add_executable(magda_portable_abi_tests devices/test_portable_abi.cpp)
target_link_libraries(magda_portable_abi_tests PRIVATE Catch2::Catch2WithMain magda_portable_module)
add_test(NAME portable_device_abi COMMAND magda_portable_abi_tests)
