/* Keep the assertion-based test suite active in release builds. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../implementation/synthetic.inc"
