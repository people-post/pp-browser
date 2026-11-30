# The live session's own tests: the media leg's health (common/media), the wire values calls and broadcast send,
# pinned byte for byte (a publisher's relay stream id), the direct leg's decisions and control codec, and the pure
# session logic (the seat, mobility and path policy, adaptation, the planners' decisions, the leg's errors, the hop's
# key ring).
pp_browser_add_lib_folder_tests(
  pp_lib_live
  pp_browser_live_test)
