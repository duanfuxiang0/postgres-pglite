/*-------------------------------------------------------------------------
 *
 * printtup.c
 *	  Routines to print out tuples to the destination (both frontend
 *	  clients and standalone backends are supported here).
 *
 *
 * Portions Copyright (c) 1996-2024, PostgreSQL Global Development Group
 * Portions Copyright (c) 1994, Regents of the University of California
 *
 * IDENTIFICATION
 *	  src/backend/access/common/printtup.c
 *
 *-------------------------------------------------------------------------
 */
#include "postgres.h"

#include "access/printtup.h"
#include "libpq/pqformat.h"
#include "libpq/protocol.h"
#include "tcop/pquery.h"
#include "utils/lsyscache.h"
#include "utils/memdebug.h"
#include "utils/memutils.h"

#ifdef PGLITE_NATIVE_BUILD
#include "pglite/result_hook.h"
#endif


static void printtup_startup(DestReceiver *self, int operation,
							 TupleDesc typeinfo);
static bool printtup(TupleTableSlot *slot, DestReceiver *self);
static void printtup_shutdown(DestReceiver *self);
static void printtup_destroy(DestReceiver *self);

/* ----------------------------------------------------------------
 *		printtup / debugtup support
 * ----------------------------------------------------------------
 */

/* ----------------
 *		Private state for a printtup destination object
 *
 * NOTE: finfo is the lookup info for either typoutput or typsend, whichever
 * we are using for this column.
 * ----------------
 */
typedef struct
{								/* Per-attribute information */
	Oid			typoutput;		/* Oid for the type's text output fn */
	Oid			typsend;		/* Oid for the type's binary output fn */
	bool		typisvarlena;	/* is it varlena (ie possibly toastable)? */
	int16		format;			/* format code for this column */
	FmgrInfo	finfo;			/* Precomputed call info for output fn */
} PrinttupAttrInfo;

typedef struct
{
	DestReceiver pub;			/* publicly-known function pointers */
	Portal		portal;			/* the Portal we are printing from */
	bool		sendDescrip;	/* send RowDescription at startup? */
	TupleDesc	attrinfo;		/* The attr info we are set up for */
	int			nattrs;
	PrinttupAttrInfo *myinfo;	/* Cached info about each attr */
	StringInfoData buf;			/* output buffer (*not* in tmpcontext) */
	MemoryContext tmpcontext;	/* Memory context for per-row workspace */
} DR_printtup;

/* ----------------
 *		Initialize: create a DestReceiver for printtup
 * ----------------
 */
DestReceiver *
printtup_create_DR(CommandDest dest)
{
	DR_printtup *self = (DR_printtup *) palloc0(sizeof(DR_printtup));

	self->pub.receiveSlot = printtup;	/* might get changed later */
	self->pub.rStartup = printtup_startup;
	self->pub.rShutdown = printtup_shutdown;
	self->pub.rDestroy = printtup_destroy;
	self->pub.mydest = dest;

	/*
	 * Send T message automatically if DestRemote, but not if
	 * DestRemoteExecute
	 */
	self->sendDescrip = (dest == DestRemote);

	self->attrinfo = NULL;
	self->nattrs = 0;
	self->myinfo = NULL;
	self->buf.data = NULL;
	self->tmpcontext = NULL;

	return (DestReceiver *) self;
}

/*
 * Set parameters for a DestRemote (or DestRemoteExecute) receiver
 */
void
SetRemoteDestReceiverParams(DestReceiver *self, Portal portal)
{
	DR_printtup *myState = (DR_printtup *) self;

	Assert(myState->pub.mydest == DestRemote ||
		   myState->pub.mydest == DestRemoteExecute);

	myState->portal = portal;
}

static void
printtup_startup(DestReceiver *self, int operation, TupleDesc typeinfo)
{
	DR_printtup *myState = (DR_printtup *) self;
	Portal		portal = myState->portal;

	/*
	 * Create I/O buffer to be used for all messages.  This cannot be inside
	 * tmpcontext, since we want to re-use it across rows.
	 */
	initStringInfo(&myState->buf);

	/*
	 * Create a temporary memory context that we can reset once per row to
	 * recover palloc'd memory.  This avoids any problems with leaks inside
	 * datatype output routines, and should be faster than retail pfree's
	 * anyway.
	 */
	myState->tmpcontext = AllocSetContextCreate(CurrentMemoryContext,
												"printtup",
												ALLOCSET_DEFAULT_SIZES);

	/*
	 * If we are supposed to emit row descriptions, then send the tuple
	 * descriptor of the tuples.
	 */
	if (myState->sendDescrip)
		SendRowDescriptionMessage(&myState->buf,
								  typeinfo,
								  FetchPortalTargetList(portal),
								  portal->formats);

	/* ----------------
	 * We could set up the derived attr info at this time, but we postpone it
	 * until the first call of printtup, for 2 reasons:
	 * 1. We don't waste time (compared to the old way) if there are no
	 *	  tuples at all to output.
	 * 2. Checking in printtup allows us to handle the case that the tuples
	 *	  change type midway through (although this probably can't happen in
	 *	  the current executor).
	 * ----------------
	 */
}

/*
 * SendRowDescriptionMessage --- send a RowDescription message to the frontend
 *
 * Notes: the TupleDesc has typically been manufactured by ExecTypeFromTL()
 * or some similar function; it does not contain a full set of fields.
 * The targetlist will be NIL when executing a utility function that does
 * not have a plan.  If the targetlist isn't NIL then it is a Query node's
 * targetlist; it is up to us to ignore resjunk columns in it.  The formats[]
 * array pointer might be NULL (if we are doing Describe on a prepared stmt);
 * send zeroes for the format codes in that case.
 */
void
SendRowDescriptionMessage(StringInfo buf, TupleDesc typeinfo,
						  List *targetlist, int16 *formats)
{
	int			natts = typeinfo->natts;
	int			i;
	ListCell   *tlist_item = list_head(targetlist);
#ifdef PGLITE_NATIVE_BUILD
	PgliteResultField *pgl_fields = NULL;

	if (pglite_proto_hook_active())
		pgl_fields = (PgliteResultField *)
			palloc0(sizeof(PgliteResultField) * natts);
#endif

	/* tuple descriptor message type */
	pq_beginmessage_reuse(buf, PqMsg_RowDescription);
	/* # of attrs in tuples */
	pq_sendint16(buf, natts);

	/*
	 * Preallocate memory for the entire message to be sent. That allows to
	 * use the significantly faster inline pqformat.h functions and to avoid
	 * reallocations.
	 *
	 * Have to overestimate the size of the column-names, to account for
	 * character set overhead.
	 */
	enlargeStringInfo(buf, (NAMEDATALEN * MAX_CONVERSION_GROWTH /* attname */
							+ sizeof(Oid)	/* resorigtbl */
							+ sizeof(AttrNumber)	/* resorigcol */
							+ sizeof(Oid)	/* atttypid */
							+ sizeof(int16) /* attlen */
							+ sizeof(int32) /* attypmod */
							+ sizeof(int16) /* format */
							) * natts);

	for (i = 0; i < natts; ++i)
	{
		Form_pg_attribute att = TupleDescAttr(typeinfo, i);
		Oid			atttypid = att->atttypid;
		int32		atttypmod = att->atttypmod;
		Oid			resorigtbl;
		AttrNumber	resorigcol;
		int16		format;

		/*
		 * If column is a domain, send the base type and typmod instead.
		 * Lookup before sending any ints, for efficiency.
		 */
		atttypid = getBaseTypeAndTypmod(atttypid, &atttypmod);

		/* Do we have a non-resjunk tlist item? */
		while (tlist_item &&
			   ((TargetEntry *) lfirst(tlist_item))->resjunk)
			tlist_item = lnext(targetlist, tlist_item);
		if (tlist_item)
		{
			TargetEntry *tle = (TargetEntry *) lfirst(tlist_item);

			resorigtbl = tle->resorigtbl;
			resorigcol = tle->resorigcol;
			tlist_item = lnext(targetlist, tlist_item);
		}
		else
		{
			/* No info available, so send zeroes */
			resorigtbl = 0;
			resorigcol = 0;
		}

		if (formats)
			format = formats[i];
		else
			format = 0;

		pq_writestring(buf, NameStr(att->attname));
		pq_writeint32(buf, resorigtbl);
		pq_writeint16(buf, resorigcol);
		pq_writeint32(buf, atttypid);
		pq_writeint16(buf, att->attlen);
		pq_writeint32(buf, atttypmod);
		pq_writeint16(buf, format);

#ifdef PGLITE_NATIVE_BUILD
		if (pgl_fields)
		{
			PgliteResultField *dst = &pgl_fields[i];

			dst->name = pstrdup(NameStr(att->attname));
			dst->table_oid = (uint32) resorigtbl;
			dst->column_attno = (int32) resorigcol;
			dst->type_oid = (uint32) atttypid;
			dst->type_len = att->attlen;
			dst->type_mod = atttypmod;
			dst->format_code = format;
		}
#endif
	}

	pq_endmessage_reuse(buf);

#ifdef PGLITE_NATIVE_BUILD
	if (pgl_fields)
	{
		pglite_proto_emit_row_description(natts, pgl_fields);
		for (i = 0; i < natts; ++i)
		{
			if (pgl_fields[i].name)
				pfree((char *) pgl_fields[i].name);
		}
		pfree(pgl_fields);
	}
#endif
}

/*
 * Get the lookup info that printtup() needs
 */
static void
printtup_prepare_info(DR_printtup *myState, TupleDesc typeinfo, int numAttrs)
{
	int16	   *formats = myState->portal->formats;
	int			i;

	/* get rid of any old data */
	if (myState->myinfo)
		pfree(myState->myinfo);
	myState->myinfo = NULL;

	myState->attrinfo = typeinfo;
	myState->nattrs = numAttrs;
	if (numAttrs <= 0)
		return;

	myState->myinfo = (PrinttupAttrInfo *)
		palloc0(numAttrs * sizeof(PrinttupAttrInfo));

	for (i = 0; i < numAttrs; i++)
	{
		PrinttupAttrInfo *thisState = myState->myinfo + i;
		int16		format = (formats ? formats[i] : 0);
		Form_pg_attribute attr = TupleDescAttr(typeinfo, i);

		thisState->format = format;
		if (format == 0)
		{
			getTypeOutputInfo(attr->atttypid,
							  &thisState->typoutput,
							  &thisState->typisvarlena);
			fmgr_info(thisState->typoutput, &thisState->finfo);
		}
		else if (format == 1)
		{
			getTypeBinaryOutputInfo(attr->atttypid,
									&thisState->typsend,
									&thisState->typisvarlena);
			fmgr_info(thisState->typsend, &thisState->finfo);
		}
		else
			ereport(ERROR,
					(errcode(ERRCODE_INVALID_PARAMETER_VALUE),
					 errmsg("unsupported format code: %d", format)));
	}
}

/* ----------------
 *		printtup --- send a tuple to the client
 *
 * Note: if you change this function, see also serializeAnalyzeReceive
 * in explain.c, which is meant to replicate the computations done here.
 * ----------------
 */
static bool
printtup(TupleTableSlot *slot, DestReceiver *self)
{
	TupleDesc	typeinfo = slot->tts_tupleDescriptor;
	DR_printtup *myState = (DR_printtup *) self;
	MemoryContext oldcontext;
	StringInfo	buf = &myState->buf;
	int			natts = typeinfo->natts;
	int			i;
#ifdef PGLITE_NATIVE_BUILD
	const char **pgl_values = NULL;
	int		   *pgl_lengths = NULL;
	int16	   *pgl_formats = NULL;
#endif

	/* Set or update my derived attribute info, if needed */
	if (myState->attrinfo != typeinfo || myState->nattrs != natts)
		printtup_prepare_info(myState, typeinfo, natts);

	/* Make sure the tuple is fully deconstructed */
	slot_getallattrs(slot);

	/* Switch into per-row context so we can recover memory below */
	oldcontext = MemoryContextSwitchTo(myState->tmpcontext);

#ifdef PGLITE_NATIVE_BUILD
	if (pglite_proto_hook_active() && natts > 0)
	{
		pgl_values = (const char **) palloc(sizeof(char *) * natts);
		pgl_lengths = (int *) palloc(sizeof(int) * natts);
		pgl_formats = (int16 *) palloc(sizeof(int16) * natts);
	}
#endif

	/*
	 * Prepare a DataRow message (note buffer is in per-query context)
	 */
	pq_beginmessage_reuse(buf, PqMsg_DataRow);

	pq_sendint16(buf, natts);

	/*
	 * send the attributes of this tuple
	 */
	for (i = 0; i < natts; ++i)
	{
		PrinttupAttrInfo *thisState = myState->myinfo + i;
		Datum		attr = slot->tts_values[i];

		if (slot->tts_isnull[i])
		{
			pq_sendint32(buf, -1);
#ifdef PGLITE_NATIVE_BUILD
			if (pgl_values)
			{
				pgl_values[i] = NULL;
				pgl_lengths[i] = -1;
				pgl_formats[i] = thisState->format;
			}
#endif
			continue;
		}

		/*
		 * Here we catch undefined bytes in datums that are returned to the
		 * client without hitting disk; see comments at the related check in
		 * PageAddItem().  This test is most useful for uncompressed,
		 * non-external datums, but we're quite likely to see such here when
		 * testing new C functions.
		 */
		if (thisState->typisvarlena)
			VALGRIND_CHECK_MEM_IS_DEFINED(DatumGetPointer(attr),
										  VARSIZE_ANY(attr));

		if (thisState->format == 0)
		{
			/* Text output */
			char	   *outputstr;

			outputstr = OutputFunctionCall(&thisState->finfo, attr);
			int text_len = (int) strlen(outputstr);
			pq_sendcountedtext(buf, outputstr, text_len);
#ifdef PGLITE_NATIVE_BUILD
			if (pgl_values)
			{
				pgl_values[i] = outputstr;
				pgl_lengths[i] = text_len;
				pgl_formats[i] = thisState->format;
			}
#endif
		}
		else
		{
			/* Binary output */
			bytea	   *outputbytes;

			outputbytes = SendFunctionCall(&thisState->finfo, attr);
			int byte_len = VARSIZE(outputbytes) - VARHDRSZ;
			pq_sendint32(buf, byte_len);
			pq_sendbytes(buf, VARDATA(outputbytes), byte_len);
#ifdef PGLITE_NATIVE_BUILD
			if (pgl_values)
			{
				pgl_values[i] = (const char *) VARDATA(outputbytes);
				pgl_lengths[i] = byte_len;
				pgl_formats[i] = thisState->format;
			}
#endif
		}
	}

#ifdef PGLITE_NATIVE_BUILD
	if (pgl_values)
		pglite_proto_emit_data_row(natts, pgl_values, pgl_lengths, pgl_formats);
#endif

	pq_endmessage_reuse(buf);

	/* Return to caller's context, and flush row's temporary memory */
	MemoryContextSwitchTo(oldcontext);
	MemoryContextReset(myState->tmpcontext);

	return true;
}

/* ----------------
 *		printtup_shutdown
 * ----------------
 */
static void
printtup_shutdown(DestReceiver *self)
{
	DR_printtup *myState = (DR_printtup *) self;

	if (myState->myinfo)
		pfree(myState->myinfo);
	myState->myinfo = NULL;

	myState->attrinfo = NULL;

	if (myState->buf.data)
		pfree(myState->buf.data);
	myState->buf.data = NULL;

	if (myState->tmpcontext)
		MemoryContextDelete(myState->tmpcontext);
	myState->tmpcontext = NULL;
}

/* ----------------
 *		printtup_destroy
 * ----------------
 */
static void
printtup_destroy(DestReceiver *self)
{
	pfree(self);
}

/* ----------------
 *		printatt
 * ----------------
 */
static void
printatt(unsigned attributeId,
		 Form_pg_attribute attributeP,
		 char *value)
{
	printf("\t%2d: %s%s%s%s\t(typeid = %u, len = %d, typmod = %d, byval = %c)\n",
		   attributeId,
		   NameStr(attributeP->attname),
		   value != NULL ? " = \"" : "",
		   value != NULL ? value : "",
		   value != NULL ? "\"" : "",
		   (unsigned int) (attributeP->atttypid),
		   attributeP->attlen,
		   attributeP->atttypmod,
		   attributeP->attbyval ? 't' : 'f');
}

/* ----------------
 *		debugStartup - prepare to print tuples for an interactive backend
 * ----------------
 */
void
debugStartup(DestReceiver *self, int operation, TupleDesc typeinfo)
{
	int			natts = typeinfo->natts;
	int			i;
#ifdef PGLITE_NATIVE_BUILD
	bool		quiet = pglite_proto_hook_active();
#endif

	/*
	 * show the return type of the tuples
	 */
#ifdef PGLITE_NATIVE_BUILD
	if (!quiet)
#endif
	{
		for (i = 0; i < natts; ++i)
			printatt((unsigned) i + 1, TupleDescAttr(typeinfo, i), NULL);
		printf("\t----\n");
	}

#ifdef PGLITE_NATIVE_BUILD
	/*
	 * The native runtime executes queries via the interactive (DestDebug)
	 * pipeline, not the libpq (DestRemote) printtup receiver. Emit protocol
	 * hook events here too, so the native C API can capture results.
	 */
	if (pglite_proto_hook_active() && natts > 0)
	{
		PgliteResultField *pgl_fields;

		pgl_fields = (PgliteResultField *)
			palloc0(sizeof(PgliteResultField) * natts);

		for (i = 0; i < natts; i++)
		{
			Form_pg_attribute att = TupleDescAttr(typeinfo, i);
			int32 atttypmod = att->atttypmod;
			Oid atttypid = getBaseTypeAndTypmod(att->atttypid, &atttypmod);

			pgl_fields[i].name = pstrdup(NameStr(att->attname));
			pgl_fields[i].table_oid = 0;
			pgl_fields[i].column_attno = 0;
			pgl_fields[i].type_oid = (uint32) atttypid;
			pgl_fields[i].type_len = att->attlen;
			pgl_fields[i].type_mod = atttypmod;
			pgl_fields[i].format_code = 0;
		}

		pglite_proto_emit_row_description(natts, pgl_fields);
		for (i = 0; i < natts; i++)
		{
			if (pgl_fields[i].name)
				pfree((char *) pgl_fields[i].name);
		}
		pfree(pgl_fields);
	}
#else
	(void) self;
	(void) operation;
#endif
}

/* ----------------
 *		debugtup - print one tuple for an interactive backend
 * ----------------
 */
bool
debugtup(TupleTableSlot *slot, DestReceiver *self)
{
	TupleDesc	typeinfo = slot->tts_tupleDescriptor;
	int			natts = typeinfo->natts;
	int			i;
	Datum		attr;
	char	   *value;
	bool		isnull;
	Oid			typoutput;
	bool		typisvarlena;
#ifdef PGLITE_NATIVE_BUILD
	const char **pgl_values = NULL;
	int		   *pgl_lengths = NULL;
	int16	   *pgl_formats = NULL;
	bool		quiet = pglite_proto_hook_active();
#endif

	for (i = 0; i < natts; ++i)
	{
		attr = slot_getattr(slot, i + 1, &isnull);
#ifdef PGLITE_NATIVE_BUILD
		if (pglite_proto_hook_active() && pgl_values == NULL && natts > 0)
		{
			pgl_values = (const char **) palloc(sizeof(char *) * natts);
			pgl_lengths = (int *) palloc(sizeof(int) * natts);
			pgl_formats = (int16 *) palloc(sizeof(int16) * natts);
			memset(pgl_values, 0, sizeof(char *) * natts);
			for (int j = 0; j < natts; j++)
			{
				pgl_lengths[j] = -1;
				pgl_formats[j] = 0;
			}
		}
#endif
		if (isnull)
			continue;
		getTypeOutputInfo(TupleDescAttr(typeinfo, i)->atttypid,
						  &typoutput, &typisvarlena);

		value = OidOutputFunctionCall(typoutput, attr);

#ifdef PGLITE_NATIVE_BUILD
		if (pgl_values)
		{
			pgl_values[i] = value;
			pgl_lengths[i] = (int) strlen(value);
			pgl_formats[i] = 0;
		}
#endif
		/* Avoid dumping huge result sets when a protocol hook is consuming rows. */
#ifdef PGLITE_NATIVE_BUILD
		if (!quiet)
#endif
			printatt((unsigned) i + 1, TupleDescAttr(typeinfo, i), value);
	}
#ifdef PGLITE_NATIVE_BUILD
	if (!quiet)
#endif
		printf("\t----\n");

#ifdef PGLITE_NATIVE_BUILD
	if (pgl_values)
	{
		pglite_proto_emit_data_row(natts, pgl_values, pgl_lengths, pgl_formats);
		/*
		 * Free OidOutputFunctionCall() results. The hook is synchronous; the
		 * native C API copies values before returning to us.
		 */
		for (i = 0; i < natts; i++)
		{
			if (pgl_values[i])
				pfree((char *) pgl_values[i]);
		}
		pfree(pgl_values);
		pfree(pgl_lengths);
		pfree(pgl_formats);
	}
#else
	(void) self;
#endif

	return true;
}
