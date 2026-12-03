/* GigE Vision 3.0.00 chapters 12 and 17, GVCP message channel. */
#ifndef GC_GIGE_WIRE_GVCP_EVENT_H
#define GC_GIGE_WIRE_GVCP_EVENT_H

#include "gvcp.h"

#define GVCP_EVENT		0x00c0
#define GVCP_EVENT_DATA		0x00c2
#define GEV_MESSAGE_CHANNELS	0x0900
#define GEV_MESSAGE_PORT	0x0b00
#define GEV_MESSAGE_IP		0x0b10
#define GEV_MESSAGE_TIMEOUT	0x0b14
#define GEV_MESSAGE_RETRY	0x0b18
#define GEV_MESSAGE_SOURCE	0x0b1c
#define GEV_CAP_EVENT		(1U << 3)
#define GEV_CAP_EVENT_DATA	(1U << 4)
#define GEV_EVENT_HEADER	16
#define GEV_EVENT_EXT_HEADER	24

#endif /* GC_GIGE_WIRE_GVCP_EVENT_H */
