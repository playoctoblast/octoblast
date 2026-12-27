// ps4/src/app_stubs.cpp -- PS4-6: the host seams the real app asks the host for, as thin stubs. Each entry names the job that replaces it.
// None is needed today: the stub main links EVERY object of the real app (whole-archive of ui, app, session, wmnet, lansrv, voice, plus
// the core, ImGui and SDL) with no undefined reference, because the shared code reaches the host only through interface objects that
// the host's main passes in (app20/app/app_api.h, session/session_api.h). PS4-8 writes that main; if it needs a link-time seam,
// it lands here first, with the replacing job named. (docs/v35/PS4-6.md, "Stubs")
