if(NOT DEFINED DRIVER_SOURCE)
    message(FATAL_ERROR "DRIVER_SOURCE is required")
endif()

file(READ "${DRIVER_SOURCE}" driver_text)
set(callback_signature
    "static void play_event_callback(uint32_t event, uint32_t user)\n{")
string(FIND "${driver_text}" "${callback_signature}" callback_start)
if(callback_start EQUAL -1)
    message(FATAL_ERROR "play_event_callback definition not found")
endif()

set(callback_terminator "    portYIELD_FROM_ISR(yield);\n}")
string(FIND "${driver_text}" "${callback_terminator}" callback_end)
if(callback_end EQUAL -1 OR NOT callback_start LESS callback_end)
    message(FATAL_ERROR "play_event_callback end not found")
endif()
math(EXPR callback_length
    "${callback_end} - ${callback_start} + 35")
string(SUBSTRING "${driver_text}" ${callback_start} ${callback_length}
       callback_text)
string(FIND "${callback_text}"
    "lisa_audio_tx_completion_action(" action_index)
string(FIND "${callback_text}"
    "if (tx_action == LISA_AUDIO_TX_COMPLETION_RECOVER)" recovery_index)
string(FIND "${callback_text}" "goto tx_complete;" skip_index)
string(FIND "${callback_text}"
    "if (event & CSK_DAC_EVENT_SEND_COMPLETE)" send_complete_index)
string(FIND "${callback_text}" "get_next_play_buffer(" queue_index)
string(FIND "${callback_text}" "xQueueReceiveFromISR(" isr_queue_index REVERSE)
string(FIND "${callback_text}" "submit_buffer_to_dac(" dac_submit_index)
string(FIND "${callback_text}"
    "audio_submit_event_from_isr(" publish_index REVERSE)
string(FIND "${callback_text}" "recycle_completed_buffer(" recycle_index)
string(FIND "${callback_text}" "DAC_Echo_Receive_PiPo(" echo_reload_index REVERSE)
string(FIND "${callback_text}" "tx_complete:" target_index)
string(FIND "${callback_text}"
    "audio_dispatch_recovery_from_isr(" dispatch_recovery_index)

foreach(index IN ITEMS
        action_index recovery_index skip_index send_complete_index queue_index
        isr_queue_index dac_submit_index publish_index recycle_index
        echo_reload_index target_index dispatch_recovery_index)
    if(${index} EQUAL -1)
        message(FATAL_ERROR "TX callback wiring token missing: ${index}")
    endif()
endforeach()

if(NOT action_index LESS recovery_index OR
   NOT recovery_index LESS skip_index OR
   NOT skip_index LESS send_complete_index OR
   NOT send_complete_index LESS queue_index OR
   NOT queue_index LESS target_index OR
   NOT isr_queue_index LESS target_index OR
   NOT dac_submit_index LESS target_index OR
   NOT publish_index LESS target_index OR
   NOT recycle_index LESS target_index OR
   NOT echo_reload_index LESS target_index OR
   NOT target_index LESS dispatch_recovery_index)
    message(FATAL_ERROR
        "TX dual-done jump must bypass every callback buffer handoff")
endif()

message(STATUS "Verified TX completion guard precedes every buffer handoff")
