
#include <string.h>
#include "forge.h"
#define MARSHAL_INTERNAL
#include "marshal.h"

#ifdef DEPRECATED

extern char *marshal_code_gen_type_strings[];

const uint64 marshal_parser_name_lookup[4] = {287948901175001088, 576460745995190270, 0, 0};

char *marshal_parser_comment_skip(char *text)
{
	if(text[1] == '*')
	{
		for(text++; *text != '\0'; text++)
			if((*text == '*' && text[1] == '/'))
			   return text + 2;
	}else
	{
		for(text++; *text != '\0'; text++)
			if((*text == '\n'))
			   return text + 1;
	}
	return text;
}

void marshal_parser_print(char *text)
{
	char buffer[128 + 1];
	uint i;
	buffer[128] = 0;
	for(i = 0; (*text >= 'A' && *text <= 'Z') || (*text >= 'a' && *text <= 'z') || (*text >= '0' && *text <= '9') || *text == '_'; text++)
	{
		buffer[i++] = *text;
		if(i == 128)
			printf("%s", buffer);
	}
	buffer[i] = 0;
	printf("%s", buffer);
}

void marshal_parser_print_end(char *text, char *end)
{
	char buffer[128 + 1];
	uint i, j;
	buffer[128] = 0;
	for(i = 0; *text != '\0'; text++)
	{
		for(j = 0; text[j] == end[j] && end[j] != '\0'; j++);
		if(end[j] == '\0')
			break;
		buffer[i++] = *text;
		if(i == 128)
			printf("<%s>", buffer);
	}
	buffer[i] = 0;
	printf("%s", buffer);
}

extern size_t marshal_struct_pack_sizeof(char *name, char *comment);
extern size_t marshal_struct_header_unpack_size_of(uint8 *data);
extern size_t marshal_struct_unpack(uint8 *data, MarshalTypeID *type_id, char **name, char **comment);
extern size_t marshal_struct_pack(uint8 *data, MarshalTypeID type_id, char *name, char *comment, uint8 unit);

uint marshal_parser_copy_name(char name_buffer[MARSHAL_LIMIT_NAME_SIZE_MAX], char *name)
{
	uint i;
	for(i = 0; i < MARSHAL_LIMIT_NAME_SIZE_MAX - 1 && ((*name >= 'A' && *name <= 'Z') || (*name >= 'a' && *name <= 'z') || (*name >= '0' && *name <= '9') || *name == '_'); name++) 
		name_buffer[i++] = *name; 
	name_buffer[i] = '\0';
	return i;
}


char *marshal_parser_enum(char *text, uint *enum_count, char *enum_names[256], MarshalEnumValueBuffer *enum_values, MarshalTypeID *type, MarshalParserType *types, uint *type_count)
{
	void (*convert_func)(void* read, void* write, MarshalConvertParam * param);
	MarshalConvertParam param;
	uint member_count = 0; 
	int64 current_integer_value = 0, integer_values[256];
	double current_real_value = 0, real_values[256];
	boolean decimal, orderd = TRUE;
	char *member_name = NULL;
	uint i, type_count_start, name_length;
	type_count_start = *type_count;
	MARSHAL_SKIP_WHITE_SPACE(text);
	while(*text != '\0')
	{
		if((*text >= 'a' && *text <= 'z') || (*text >= 'A' && *text <= 'Z'))
		{
#ifdef MARSHAL_DEBUG
			if(member_count > 256)
			{
				printf("Marshal ERROR: Parsing error. An enum can at most have 256 members\n");
				return NULL;
			}
#endif
			member_name = text;
			MARSHAL_SKIP_NAME(text);
			name_length = text - member_name;
		}else if(*text == '/' && (text[1] == '/' || text[1] == '*'))
		{
			text = marshal_parser_comment_skip(text);
		}else if(*text == '=')
		{
			if(member_name == NULL)
				printf("Marshal ERROR: Parsing error. = before meber.\n");
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);
			if(!marshal_expression_parser_const(text, types, *type_count, &current_integer_value, &current_real_value, *type < MARSHAL_TYPE_REAL64  ||*type > MARSHAL_TYPE_REAL64))
			{
				printf("Marshal ERROR: Parsing error. = in enum not followed by valid number or define.\n");
				return NULL;
			}
			orderd = FALSE;
			while(*text != ',' && *text != '}' && *text != '\0')
				text++;		
		}
		else if(*text == ',' || *text == '}')
		{	
			if(member_name != NULL)
			{
				types[*type_count].name = member_name;
				types[*type_count].name_length = name_length;
				types[*type_count].block_type = MARSHAL_PARSE_DEFINE;
				types[*type_count].shared.value.integer = integer_values[member_count] = current_integer_value;
				types[*type_count].shared.value.real = real_values[member_count] = current_real_value;
				member_count++;
				(*type_count)++;
				member_name = NULL;
				current_integer_value++;
				current_real_value++;
			}
			if(*text == '}')
			{
				*enum_count = member_count;
				for(i = 0; i < member_count; i++)
					enum_names[i] = types[type_count_start + i].name;
				if(!orderd)
				{				
					if(*type < MARSHAL_TYPE_END_OF_INTEGERS)
					{		
						convert_func = marshal_convert_func_simple_get(NULL, MARSHAL_TYPE_INT64, member_count, *type, member_count, &param);
						convert_func(integer_values, enum_values, &param);
					}else
					{		
						convert_func = marshal_convert_func_simple_get(NULL, MARSHAL_TYPE_REAL64, member_count, *type, member_count, &param);
						convert_func(real_values, enum_values, &param);
					}
				}else
					*type = ~0;
				return text;
			}
			text++;
		}else
		{
#ifdef MARSHAL_DEBUG
			char character[2] = {0, 0};
			character[0] = *text;
			printf("Marshal ERROR: Parsing error. Illegal character \"%s\" in enum\n", character);
			return NULL;
#endif
			break;
		}

		MARSHAL_SKIP_WHITE_SPACE(text);
	}
	*enum_count = member_count;
	return text;
}

typedef struct{
	char *name;
	MarshalTypeID type;
}MarshalTypeAltNames;

#define MARSHAL_PARSER_ALT_NAME_COUNT 8
MarshalTypeAltNames marshal_parser_alt_names[MARSHAL_PARSER_ALT_NAME_COUNT] = 
													{"bound8", MARSHAL_TYPE_BOUND_UINT8,
													"bound16", MARSHAL_TYPE_BOUND_UINT16,
													"bound32", MARSHAL_TYPE_BOUND_UINT32,
													"bound64", MARSHAL_TYPE_BOUND_UINT64,
													"real16", MARSHAL_TYPE_REAL16,
													"real32", MARSHAL_TYPE_REAL32,
													"real64", MARSHAL_TYPE_REAL64,
													"bool", MARSHAL_TYPE_BOOLEAN};


uint marshal_parser_type_find_in_array(char *text, char **array, uint array_length, uint *found)
{
	uint i, j;
	for(i = 0; i < array_length; i++)
	{
		for(j = 0; text[j] == array[i][j] && array[i][j] != '\0'; j++);
		if(array[i][j] == '\0' &&
			(text[j] < 'a' || text[j] > 'z') && 
			(text[j] < 'A' || text[j] > 'Z') && 
			(text[j] < '0' || text[j] > '9') && 
			text[j] != '_')
		{
			*found = i;
			return j;
		}
	}
	return 0;
}

char *marshal_parser_type(char *text, MarshalParserType *types, uint type_count, uint *output_type, MarshalBlockType *found)
{
	char *typedef_name = "typedef", *signed_name = "signed", *unsigned_name = "unsigned", *void_name = "void";
	char *type_name[3] = {"struct", "union", "enum"};
	MarshalBlockType type_enum[3] = {MARSHAL_BT_STRUCT, MARSHAL_BT_UNION, MARSHAL_BT_ENUM_ORDERD};
	char *alt_integer_names[8] = {"char", "short", "int", "long", "uchar", "ushort", "uint", "ulong"};
	size_t sizes[8] = {sizeof(char), sizeof(short), sizeof(int), sizeof(long), sizeof(unsigned char), sizeof(unsigned short), sizeof(unsigned int), sizeof(unsigned long)}; 
	char *t;
	uint i, j, k;
	for(i = 0; text[i] == typedef_name[i] && typedef_name[i] != '\0'; i++);
	if(typedef_name[i] == '\0')
		return text + i;

	for(j = 0; j < 3; j++)
	{
		for(i = 0; text[i] == type_name[j][i] && text[i] != '\0'; i++);
		if(type_name[j][i] == '\0' && (text[i] < 'a' || text[i] > 'z') && (text[i] < 'A' || text[i] > 'Z') && (text[i] < '0' || text[i] > '9') && text[i] != '_')
		{
			*found = type_enum[j];
			return text + i;
		}
	}

	for(i = 0; text[i] == signed_name[i] && signed_name[i] != '\0'; i++);
	if(signed_name[i] == '\0')
	{
		t = text + i;
		MARSHAL_SKIP_WHITE_SPACE(t);
		for(i = 0; i < 4; i++)
		{
			for(j = 0; t[j] == alt_integer_names[i][j] && alt_integer_names[i][j] != '\0'; j++);
			if(alt_integer_names[i][j] == '\0' &&
				(t[j] < 'a' || t[j] > 'z') && 
				(t[j] < 'A' || t[j] > 'Z') && 
				(t[j] < '0' || t[j] > '9') && 
				t[j] != '_')
			{
				for(k = 0; k < 3 && sizes[i] != marshal_type_size[k]; k++);				
				*output_type = MARSHAL_TYPE_INT8 + k;
				return t + j;
			}
		}
		if(i == 4)
		{
			printf("Marshal ERROR: Type after signed \"");
			marshal_parser_print(t);
			printf("\" not recognized\n");
			return NULL;
		}
	}

	for(i = 0; text[i] == unsigned_name[i] && unsigned_name[i] != '\0'; i++);
	if(unsigned_name[i] == '\0')
	{
		t = text + i;
		MARSHAL_SKIP_WHITE_SPACE(t);
		for(i = 0; i < 4; i++)
		{
			for(j = 0; t[j] == alt_integer_names[i][j] && alt_integer_names[i][j] != '\0'; j++);
			if(alt_integer_names[i][j] == '\0' &&
				(t[j] < 'a' || t[j] > 'z') && 
				(t[j] < 'A' || t[j] > 'Z') && 
				(t[j] < '0' || t[j] > '9') && 
				t[j] != '_')
			{
				for(k = 0; k < 3 && sizes[i] != marshal_type_size[k]; k++);	
				*output_type = MARSHAL_TYPE_UINT8 + k;
				return t + j;
			}
		}
		if(i == 4)
		{
			printf("Marshal ERROR: Type after unsigned \"");
			marshal_parser_print(t);
			printf("\" not recognized\n");
			return NULL;
		}
	}

	for(i = 0; text[i] == void_name[i] && void_name[i] != '\0'; i++);
	if(void_name[i] == '\0' &&
		(text[i] < 'a' || text[i] > 'z') &&
		(text[i] < 'A' || text[i] > 'Z') &&
		(text[i] < '0' || text[i] > '9') &&
		text[i] != '_')
	{
		*output_type = MARSHAL_TYPE_POINTER_NUMBER;
		return text + i;
	}

	for(i = 0; i < 8; i++)
	{
		for(j = 0; text[j] == alt_integer_names[i][j] && alt_integer_names[i][j] != '\0'; j++);
		if(alt_integer_names[i][j] == '\0' &&
			(text[j] < 'a' || text[j] > 'z') && 
			(text[j] < 'A' || text[j] > 'Z') && 
			(text[j] < '0' || text[j] > '9') && 
			text[j] != '_')
		{
			if(i == 0)
			{
				*output_type = MARSHAL_TYPE_TEXT;
			}else if(i < 4)
			{
				for(k = 0; k < 3 && sizes[i] != marshal_type_size[k]; k++);	
				*output_type = MARSHAL_TYPE_INT8 + k;
			}else
			{
				for(k = 4; k < 7 && sizes[i] != marshal_type_size[k]; k++);	
				*output_type = MARSHAL_TYPE_INT8 + k;
			}
			return text + j;
		}
	}



	for(i = 0; i < MARSHAL_TYPE_END_OF_KNOWN; i++)
	{
		for(j = 0; text[j] == marshal_type_c_names[i][j] && marshal_type_c_names[i][j] != '\0'; j++);
		if(marshal_type_c_names[i][j] == '\0' &&
			(text[j] < 'a' || text[j] > 'z') && 
			(text[j] < 'A' || text[j] > 'Z') && 
			(text[j] < '0' || text[j] > '9') && 
			text[j] != '_')
		{
			*output_type = i;
			return text + j;
		}
	}

	for(i = 0; i < MARSHAL_PARSER_ALT_NAME_COUNT; i++)
	{
		for(j = 0; text[j] == marshal_parser_alt_names[i].name[j] && marshal_parser_alt_names[i].name[j] != '\0'; j++);
		if(marshal_parser_alt_names[i].name[j] == '\0' &&
			(text[j] < 'a' || text[j] > 'z') && 
			(text[j] < 'A' || text[j] > 'Z') && 
			(text[j] < '0' || text[j] > '9') && 
			text[j] != '_')
		{
			*output_type = marshal_parser_alt_names[i].type;
			return text + j;
		}
	}

	

	t = text;
	MARSHAL_SKIP_NAME(t);

	for(i = 0; i < type_count; i++)
	{
		if(t - text == types[i].name_length && 0 == memcmp(text, types[i].name, types[i].name_length))
		{
			*output_type = types[i].shared.member.type_id;
			return t;
		}
	}
	printf("Marshal ERROR: Type \"");
	marshal_parser_print(text);
	printf("\" not recognized\n");
	return NULL;

}

boolean marshal_parser_vector_expression(MarshalParserMember *members, uint member_count, MarshalParseBuffers *buffers, boolean flexible)
{
	double double_value[2];
	int64 integer_value[2];
	uint i;	
	for(i = 0; i < member_count; i++)
	{
		if(members[i].vector.expression != NULL)
		{
			if(marshal_expression_parser_const(members[i].vector.expression, buffers->types, buffers->type_count, &integer_value, &double_value, TRUE))
			{	
				members[i].vector.expression = NULL;
				members[i].vector.value = (uint64)integer_value[0];
			}else
			{
				members[i].vector.value = 1;
				if(flexible && i + 1 == member_count)
					return TRUE;			
				printf("Marshal ERROR: vector expression is not constant\n");
				return FALSE;  // Allow for flexible arrays on layouts;
			}
		}else
			members[i].vector.value = 1;
	}
	return TRUE;
}

char *marshal_parser_member(char *text, MarshalParserMember *member, MarshalParseBuffers *buffers)
{
	char *struct_name = "struct", *union_nameX = "union", *enum_name = "enum";
	MarshalParserMember members_next[256];
	MarshalTypeID enum_type = MARSHAL_TYPE_INT32;
	char *enum_names[256], *t;
	MarshalEnumValueBuffer enum_values;
	int64 value;
	MarshalBlockType found = ~0;
	double double_value;
	uint i, j, name_count = 0, member_count = 0, enum_count = 0;

	MARSHAL_SKIP_WHITE_SPACE(text);
	if(*text == '}')
	{
		printf("Marshal ERROR: Unexpected }\n");
		return NULL;
	}

	member->type = ~0;
	member->indirection_count = 0;
	member->unit = 0;
	member->vector.expression = NULL;
	member->name = NULL;
	member->comment = NULL;
	member->default_value = NULL; 
	member->id = NULL;
	member->included = MARSHAL_PMI_INCLUDE;
	while(*text != '\0' && *text != '}')
	{
		if(*text >= 'a' && *text <= 'z' || *text >= 'A' && *text <= 'Z')
		{
			if(member->type == ~0 && found == ~0)
			{
				t = text;
				text = marshal_parser_type(text, buffers->types, buffers->type_count, &member->type, &found);
				if(text == NULL)
					return NULL;
			}else
#ifdef MARSHAL_DEBUG
			if(member->name != NULL)
			{
				printf("Marshal ERROR: Parsing error. Member name already given.\n");
				return NULL;
			}else
#endif
			member->name = text;
			MARSHAL_SKIP_NAME(text);					
		}else if(*text == '/' && (text[1] == '/' || text[1] == '*'))
		{
			member->comment = text;
			text = marshal_parser_comment_skip(text);
			printf("%s", text);
		}else if(*text == '*') // indirection
		{
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);
			if(member->indirection_count == MARSHAL_LIMIT_ALLOCATION_DIMENSIONS_FOLD_MAX + 1)
			{
				printf("Marshal ERROR: Parsing error. member, has more indirections than  MARSHAL_LIMIT_ALLOCATION_DIMENSIONS_FOLD_MAX + 1.\n");
				return NULL;
			}
			if(*text == '[')
			{
				member->indirection_expressions[member->indirection_count] = &text[1];
				while(*text == '[')
				{	
					while(*text != ']' && *text != '\0')
						text++;
					if(*text == '\0')
					{
						printf("Marshal ERROR: Parsing error. unexpected end of expression. missing \"]\"\n");
						return NULL;
					}
					text++;
					MARSHAL_SKIP_WHITE_SPACE(text);
				}
			}else
				member->indirection_expressions[member->indirection_count] = NULL;
			member->indirection_count++;

		}else if(*text == '[') // vector
		{
			if(member->vector.expression != NULL)
			{
				printf("Marshal ERROR: Parsing error. a member vector can not have multiple dimentions\n");
				return NULL;
			}
			text++;

			MARSHAL_SKIP_WHITE_SPACE(text);
			member->vector.expression = text;
			while(*text != ']' && *text != '\0')
				text++;
			if(*text == '\0')
			{
				printf("Marshal ERROR: Parsing error. unexpected end of expression. missing \"]\"\n");
				return NULL;
			}
			text++;
		}else if(*text == '=') // defaults
		{
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);
			if(*text == '{')
			{
				member->default_value = text;
				while(*text != '}' && *text != '\0')
					text++;
				if(*text == '\0')
				{
					printf("Marshal ERROR: Parase error: not propperly terminated initialization\n");
					return NULL;
				}
				text++;
			}else if(*text == '\"')
			{
				member->default_value = text;
				text++;
				while(*text != '\"' && *text != '\0')
					text++;
				if(*text == '\0')
				{
					printf("Marshal ERROR: Parase error: not propperly terminated initialization\n");
					return NULL;
				}
				text++;
			}else 
			{
				member->default_value = text;
				while(*text != ';' && *text != '\0' && *text != '$' && (*text != '/' || (text[1] != '/' && text[1] != '*')))
					text++;
			}	
		}		
		else if(*text == '#') // unit
		{
			if(text[1] == 'd' && text[2] == 'e' && text[3] == 'f' && text[4] == 'i' && text[5] == 'n' && text[6] == 'e')
			{
				text += sizeof "#define" - 1;
				MARSHAL_SKIP_WHITE_SPACE(text);
				buffers->types[buffers->type_count].name = text;
				buffers->types[buffers->type_count].block_type = MARSHAL_PARSE_DEFINE;
				MARSHAL_SKIP_NAME(text);
				buffers->types[buffers->type_count].name_length = text - buffers->types[buffers->type_count].name;
				MARSHAL_SKIP_WHITE_SPACE(text);

				if(!marshal_expression_parser_const(text, buffers->types, buffers->type_count, &buffers->types[buffers->type_count].shared.value.integer, &buffers->types[buffers->type_count].shared.value.real, FALSE))
				{
					printf("Marshal ERROR: Define is not a constant expression\n");
					return NULL;	
				}
				buffers->type_count++;
				while(*text != '\n' && *text != '\0')
					text++;				
			}else
			{
				char buffer[MARSHAL_UNIT_BUFFER_SIZE];
				text++;
				for(i = 0; *text > ' ' && *text != ';' && *text != ','; i++)
				{
					if(i == MARSHAL_UNIT_BUFFER_SIZE - 1)
					{
						printf("Marshal ERROR: Parase error: unit is too long\n");
						return NULL;
					}
					buffer[i] = *text++;
				}
				buffer[i] = '\0';
				member->unit = marshal_units_member_text_to_unit(buffer);
			}
		}
		else if(*text == ':') // enum value, or enum type
		{
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);

			if(*text >= 'a' && *text <= 'z' || *text >= 'A' && *text <= 'Z' || *text >= '0' && *text <= '9')
			{
				member->id = text;
				MARSHAL_SKIP_NAME(text);
			}
#ifdef MARSHAL_DEBUG
			else
			{
				printf("Marshal ERROR: Parase error: uinion members must be names or numbers.\n");
				return NULL;
			}
#endif
		}
		else if(*text == '{') // enum value
		{
#ifdef MARSHAL_DEBUG
			if(found == ~0)
			{
				printf("Marshal ERROR: Parase error: { and } can only be used for unions and structs.\n");
				return NULL;
			}
#endif


			if(found == MARSHAL_BT_ENUM_ORDERD)
			{
				text++;
				if(member->id != NULL)
				{
					if(NULL == marshal_parser_type(member->id, buffers->types, buffers->type_count, &enum_type, &found))
						return NULL;
				}
				text = marshal_parser_enum(text, &enum_count, enum_names, &enum_values, &enum_type, buffers->types, &buffers->type_count);
			}else if(found == MARSHAL_BT_STRUCT || found == MARSHAL_BT_UNION)
			{
				member_count = 0;
				for(text = marshal_parser_member(text + 1, &members_next[member_count++], buffers); 
					text != NULL &&
					*text != '}' && 
					*text != '\0'; 
					text = marshal_parser_member(text, &members_next[member_count++], buffers));
			}
			if(text == NULL)
				return NULL;
			if(*text != '}')
			{
				printf("Marshal ERROR: Struct not terminated with an }.\n");
				return NULL;
			}
			text++;
		}else if(*text == ';')
		{
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);
			if(*text == '/' && (text[1] == '/' || text[1] == '*'))
			{
				member->comment = text;
				text = marshal_parser_comment_skip(text);
			}
			if(found == MARSHAL_BT_ENUM_ORDERD || found == MARSHAL_BT_ENUM_UNORDERD)
			{
				if(enum_count == 0)
				{
					printf("Marshal ERROR: Enum does not have any members\n");
					return NULL;
				}
				if(member->name == NULL)
				{
					printf("Marshal ERROR: Enum is missing a name\n");
					return NULL;
				}
				member->type = marshal_parser_create_marshal_enum(member->name, enum_count, enum_names, &enum_values, enum_type, buffers);
			}else if(found == MARSHAL_BT_STRUCT || found == MARSHAL_BT_UNION)
			{
				if(member_count == 0)
				{
					if(found == MARSHAL_BT_STRUCT)
						printf("Marshal ERROR: Struct does not have any members\n");
					else
						printf("Marshal ERROR: Union does not have any members\n");
					return NULL;
				}
				if(!marshal_parser_vector_expression(members_next, member_count, buffers, buffers->layout_buffer != NULL && found == MARSHAL_BT_STRUCT))
					return NULL;
				if(buffers->layout_buffer != NULL)
					buffers->layout_buffer_used += marshal_parser_layout_create(&buffers->layout_buffer[buffers->layout_buffer_used], members_next, member_count, buffers->types, buffers->type_count, buffers->ids[found]);
				if(found == MARSHAL_BT_STRUCT)
					member->type = marshal_parser_create_marshal_struct(member->name, member->comment, members_next, member_count, buffers);
				else
					member->type = marshal_parser_create_marshal_union(member->name, members_next, member_count, buffers);
			}else
			{
				if(member->type == ~0)
				{
					printf("Marshal ERROR: decclaration is missing a type\n");
					return NULL;
				}
				if(member->name == NULL)
				{
					printf("Marshal ERROR: Type is missing a name\n");
					return NULL;
				}
			}
			break;
		}else
		{
			printf("Marshal ERROR: Unexpected character %u\n", (uint)*text);
			return NULL;
		}
		MARSHAL_SKIP_WHITE_SPACE(text);
	}
	if(*text == '}')
		return text;
	return text;
}



char *marshal_parser(char *text, MarshalParseBuffers *buffers)
{
/*	if(!marshal_parser_vector_expression(members_next, member_count, buffers, buffers->layout_buffer != NULL && found == MARSHAL_BT_STRUCT))
		return NULL;
	if(buffers->layout_buffer != NULL)
		buffers->layout_buffer_used += marshal_parser_layout_create(&buffers->layout_buffer[buffers->layout_buffer_used], members_next, member_count, buffers->types, buffers->type_count, buffers->ids[found]);
	if(found == MARSHAL_BT_STRUCT)
		member->type = marshal_parser_create_marshal_struct(member->name, member->comment, members_next, member_count, buffers);
	else
		member->type = marshal_parser_create_marshal_union(member->name, members_next, member_count, buffers);
*/
}

char *marshal_parser(char *text, MarshalParseBuffers *buffers)
{
	char *struct_name = "struct", *union_nameX = "union", *enum_name = "enum";
	MarshalParserMember member_buffer[256], *m;
	MarshalTypeID enum_type = MARSHAL_TYPE_INT32;
	char *enum_names[256], *t;
	MarshalEnumValueBuffer enum_values;
	int64 value;
	MarshalBlockType found = ~0;
	double double_value;
	uint i, j, name_count = 0, member_count = 0, enum_count = 0;

	MARSHAL_SKIP_WHITE_SPACE(text);
	if(*text == '}')
	{
		printf("Marshal ERROR: Unexpected }\n");
		return NULL;
	}
	m = member_buffer;
	m->type = ~0;
	m->indirection = FALSE;
	m->unit = 0;
	m->vector.expression = NULL;
	m->name = NULL;
	m->comment = NULL;
	m->default_value = NULL;
	m->id = NULL;
	m->included = MARSHAL_PMI_INCLUDE;
	while(*text != '\0')
	{
		if(*text >= 'a' && *text <= 'z' || *text >= 'A' && *text <= 'Z')
		{
			if(m->type == ~0 && found == ~0)
			{
				t = text;
				text = marshal_parser_type(text, buffers->types, buffers->type_count, &m->type, &found);
				if(text == NULL)
					return NULL;
			} else
#ifdef MARSHAL_DEBUG
			if(m->name != NULL)
			{
				printf("Marshal ERROR: Parsing error. Member name already given.\n");
				return NULL;
			} else
#endif
			m->name = text;
			MARSHAL_SKIP_NAME(text);
		} else if(*text == '/' && (text[1] == '/' || text[1] == '*'))
		{
			m->comment = text;
			text = marshal_parser_comment_skip(text);
		} else if(*text == '*') // indirection
		{
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);
			if(m->indirection)
			{
				printf("Marshal ERROR: Parsing error. Poiners can only have one level of indirections.\n");
				return NULL;
			}
			if(*text == '[')
			{
				m->indirection_expressions = text;
				while(*text == '[')
				{
					while(*text != ']' && *text != '\0')
						text++;
					if(*text == '\0')
					{
						printf("Marshal ERROR: Parsing error. unexpected end of expression. missing \"]\"\n");
						return NULL;
					}
					text++;
					MARSHAL_SKIP_WHITE_SPACE(text);
				}
			} else
				m->indirection_expressions = NULL;
			m->indirection = 0;

		} else if(*text == '[') // vector
		{
			if(m->vector.expression != NULL)
			{
				printf("Marshal ERROR: Parsing error. a member vector can not have multiple dimentions\n");
				return NULL;
			}
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);
			m->vector.expression = text;
			while(*text != ']' && *text != '\0')
				text++;
			if(*text == '\0')
			{
				printf("Marshal ERROR: Parsing error. unexpected end of expression. missing \"]\"\n");
				return NULL;
			}
			text++;
		} else if(*text == '=') // defaults
		{
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);
			if(*text == '{')
			{
				m->default_value = text;
				while(*text != '}' && *text != '\0')
					text++;
				if(*text == '\0')
				{
					printf("Marshal ERROR: Parase error: not propperly terminated initialization\n");
					return NULL;
				}
				text++;
			} else if(*text == '\"')
			{
				m->default_value = text;
				text++;
				while(*text != '\"' && *text != '\0')
					text++;
				if(*text == '\0')
				{
					printf("Marshal ERROR: Parase error: not propperly terminated initialization\n");
					return NULL;
				}
				text++;
			} else
			{
				m->default_value = text;
				while(*text != ';' && *text != '\0' && *text != '$' && (*text != '/' || (text[1] != '/' && text[1] != '*')))
					text++;
			}
		} else if(*text == '#') // unit
		{
			if(text[1] == 'd' && text[2] == 'e' && text[3] == 'f' && text[4] == 'i' && text[5] == 'n' && text[6] == 'e')
			{
				text += sizeof "#define" - 1;
				MARSHAL_SKIP_WHITE_SPACE(text);
				buffers->types[buffers->type_count].name = text;
				buffers->types[buffers->type_count].block_type = MARSHAL_PARSE_DEFINE;
				MARSHAL_SKIP_NAME(text);
				buffers->types[buffers->type_count].name_length = text - buffers->types[buffers->type_count].name;
				MARSHAL_SKIP_WHITE_SPACE(text);

				if(!marshal_expression_parser_const(text, buffers->types, buffers->type_count, &buffers->types[buffers->type_count].shared.value.integer, &buffers->types[buffers->type_count].shared.value.real, FALSE))
				{
					printf("Marshal ERROR: Define is not a constant expression\n");
					return NULL;
				}
				buffers->type_count++;
				while(*text != '\n' && *text != '\0')
					text++;
			} else
			{
				char buffer[MARSHAL_UNIT_BUFFER_SIZE];
				text++;
				for(i = 0; *text > ' ' && *text != ';' && *text != ','; i++)
				{
					if(i == MARSHAL_UNIT_BUFFER_SIZE - 1)
					{
						printf("Marshal ERROR: Parase error: unit is too long\n");
						return NULL;
					}
					buffer[i] = *text++;
				}
				buffer[i] = '\0';
				m->unit = marshal_units_member_text_to_unit(buffer);
			}
		} else if(*text == ':') // enum value, or enum type
		{
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);

			if(*text >= 'a' && *text <= 'z' || *text >= 'A' && *text <= 'Z' || *text >= '0' && *text <= '9')
			{
				m->id = text;
				MARSHAL_SKIP_NAME(text);
			}
#ifdef MARSHAL_DEBUG
			else
			{
				printf("Marshal ERROR: Parase error: uinion members must be names or numbers.\n");
				return NULL;
			}
#endif
		} else if(*text == '{') // enum value
		{
			printf("Entering brances {\n");
#ifdef MARSHAL_DEBUG
			if(found == ~0)
			{
				printf("Marshal ERROR: Parase error: { and } can only be used for unions and structs.\n");
				return NULL;
			}
#endif

			if(found == MARSHAL_BT_ENUM_ORDERD)
			{
				text++;
				if(m->id != NULL)
				{
					if(NULL == marshal_parser_type(m->id, buffers->types, buffers->type_count, &enum_type, &found))
						return NULL;
				}
				text = marshal_parser_enum(text, &enum_count, enum_names, &enum_values, &enum_type, buffers->types, &buffers->type_count);
				m->type = marshal_parser_create_marshal_enum(m->name, enum_count, enum_names, &enum_values, enum_type, buffers);
			}else if(found == MARSHAL_BT_STRUCT || found == MARSHAL_BT_UNION)
			{
				m->type = 1024 + MARSHAL_BT_STRUCT;
				found = ~0;
				m = &member_buffer[++member_count];
				m->type = ~0;
				m->indirection = FALSE;
				m->unit = 0;
				m->vector.expression = NULL;
				m->name = NULL;
				m->comment = NULL;
				m->default_value = NULL;
				m->id = NULL;
				m->included = MARSHAL_PMI_INCLUDE;
			}
			if(text == NULL)
				return NULL;
			text++;
		}else if(*text == '}')
		{
			i = m - member_buffer;
			printf("Leaving braces } (slot %u ", m - member_buffer);
			while(m > member_buffer && (m->type < 1024 || m->type == ~0))
				m--;
			m->member_count = (m - member_buffer) - 1;

			printf("-> %u)\n", m - member_buffer);
			m->type = 100 + MARSHAL_BT_STRUCT;
			text++;
		}else if(*text == ';')
		{
			text++;
			MARSHAL_SKIP_WHITE_SPACE(text);
			if(*text == '/' && (text[1] == '/' || text[1] == '*'))
			{
				m->comment = text;
				text = marshal_parser_comment_skip(text);
			}
			if(m >= &member_buffer[member_count])
				++member_count;
			m = &member_buffer[member_count];
			printf("; (slot %u)\n", member_count);
			m->type = ~0;
			m->indirection = FALSE;
			m->unit = 0;
			m->vector.expression = NULL;
			m->name = NULL;
			m->comment = NULL;
			m->default_value = NULL;
			m->id = NULL;
			m->included = MARSHAL_PMI_INCLUDE;


		/*	if(found == MARSHAL_BT_ENUM_ORDERD || found == MARSHAL_BT_ENUM_UNORDERD)
			{
				if(enum_count == 0)
				{
					printf("Marshal ERROR: Enum does not have any members\n");
					return NULL;
				}
				if(member->name == NULL)
				{
					printf("Marshal ERROR: Enum is missing a name\n");
					return NULL;
				}
				
			} else if(found == MARSHAL_BT_STRUCT || found == MARSHAL_BT_UNION)
			{
				if(member_count == 0)
				{
					if(found == MARSHAL_BT_STRUCT)
						printf("Marshal ERROR: Struct does not have any members\n");
					else
						printf("Marshal ERROR: Union does not have any members\n");
					return NULL;
				}
				if(!marshal_parser_vector_expression(members_next, member_count, buffers, buffers->layout_buffer != NULL && found == MARSHAL_BT_STRUCT))
					return NULL;
				if(buffers->layout_buffer != NULL)
					buffers->layout_buffer_used += marshal_parser_layout_create(&buffers->layout_buffer[buffers->layout_buffer_used], members_next, member_count, buffers->types, buffers->type_count, buffers->ids[found]);
				if(found == MARSHAL_BT_STRUCT)
					member->type = marshal_parser_create_marshal_struct(member->name, member->comment, members_next, member_count, buffers);
				else
					member->type = marshal_parser_create_marshal_union(member->name, members_next, member_count, buffers);
			} else
			{
				if(member->type == ~0)
				{
					printf("Marshal ERROR: decclaration is missing a type\n");
					return NULL;
				}
				if(member->name == NULL)
				{
					printf("Marshal ERROR: Type is missing a name\n");
					return NULL;
				}
			}*/
		} else
		{
			printf("Marshal ERROR: Unexpected character %u\n", (uint)*text);
			return NULL;
		}
		MARSHAL_SKIP_WHITE_SPACE(text);
	}
	if(*text == '}')
		return text;
	return text;
}


MarshalHandleHeader *marshal_parser_rearrange(MarshalParseBuffers *buffers)
{
	MarshalHandleHeader *h;
	size_t offset = 0, add = 0;
	uint i, block, offsets[MARSHAL_BT_COUNT - 1] = {0, 0, 0, 0}, ids[MARSHAL_BT_COUNT - 1] = {MARSHAL_TYPE_CUSTOM_ID_START + MARSHAL_BT_STRUCT, MARSHAL_TYPE_CUSTOM_ID_START + MARSHAL_BT_UNION, MARSHAL_TYPE_CUSTOM_ID_START + MARSHAL_BT_ENUM_ORDERD, MARSHAL_TYPE_CUSTOM_ID_START + MARSHAL_BT_ENUM_UNORDERD};
	MarshalTypeID type_id;
	uint8 *p;

	for(i = 0; i < MARSHAL_BT_COUNT - 1; i++)
	{
		offset += buffers->types_used[i];
		offsets[i] = buffers->allocation_size + offset - buffers->pack_buffer_used;
	}
	for(offset = 0; offset < buffers->pack_buffer_used; offset += add)
	{
		p = &buffers->pack_buffer[offset];
		block = *p & 3;
		switch(block)
		{
			case MARSHAL_BT_STRUCT :
				add = MARSHAL_PACK_STRUCT_SIZE_GET(p);
				type_id = MARSHAL_PACK_STRUCT_TYPE_ID_GET(p);
				if(type_id > ids[MARSHAL_BT_STRUCT])
					ids[MARSHAL_BT_STRUCT] = type_id;
			break;
			case MARSHAL_BT_UNION :
				add = MARSHAL_PACK_UNION_SIZE_GET(p);
				type_id = MARSHAL_PACK_UNION_TYPE_ID_GET(p);
				if(type_id > ids[MARSHAL_BT_UNION])
					ids[MARSHAL_BT_UNION] = type_id;
			break;
			case MARSHAL_BT_ENUM_ORDERD :
			case MARSHAL_BT_ENUM_UNORDERD :
				add = MARSHAL_PACK_ENUM_SIZE_GET(p);
				type_id = MARSHAL_PACK_ENUM_TYPE_ID_GET(p);
				if(type_id > ids[block])
					ids[block] = type_id;
			break;
		}
		offsets[block] -= add;
		memcpy(&buffers->pack_buffer[offsets[block]], &buffers->pack_buffer[offset], add);
	}
	if(buffers->layout_buffer != NULL)
	{
		memcpy(&buffers->pack_buffer[buffers->allocation_size - buffers->pack_buffer_used - buffers->layout_buffer_used], buffers->layout_buffer, buffers->layout_buffer_used);
	}
	h = buffers->pack_buffer;
	for(i = 0; i < MARSHAL_BT_COUNT - 1; i++)
	{	
		h->sections[i].inserts = NULL;
		h->sections[i].base_pointer = NULL;
		if(buffers->types_used[i] != 0)
			h->sections[i].base_pointer = &buffers->pack_buffer[offsets[i]];
		h->sections[i].base_size = buffers->types_used[i];
		h->sections[i].base_allocated = buffers->types_used[i];
		h->sections[i].size = buffers->types_used[i];
		h->type_next[i] = ids[i] + MARSHAL_TYPE_CUSTOM_ID_GAP;
	}
	h->sections[i].inserts = NULL;
	h->sections[i].base_pointer = NULL;
	h->sections[i].base_size = 0;
	h->sections[i].base_allocated = 0;
	h->sections[i].size = 0;
	h->expndable = FALSE;
	h->updated = FALSE;
	h->pointer_next = MARSHAL_ALLOCATION_ROOT_ID;
	h->pool_memory.allocated = buffers->allocation_size - buffers->pack_buffer_used - sizeof(MarshalHandleHeader);
	h->pool_memory.next = NULL;
	h->pool_memory.used = 0;	
	if(buffers->layout_buffer != NULL)
	{
		h->memory_layout = &buffers->pack_buffer[buffers->allocation_size - buffers->pack_buffer_used - buffers->layout_buffer_used];
		h->pool_memory.allocated -= buffers->layout_buffer_used;
		return h;
	}
	h->memory_layout = NULL;
	return h;
}


boolean marshal_parser_allocate(MarshalParseBuffers *buffers, char *string, size_t expected_data_size, boolean memory_layout)
{
	uint8 *buffer, read;
	uint type_count = 0, compute_count = 0;
	size_t size, layout_size, packed_size, string_length;
	const uint64 parse_lookup[4] = {288248002697494529, 11259136641597440, 0, 0};
	uint i;
	char  *s;

	buffers->ids[MARSHAL_BT_STRUCT] = MARSHAL_TYPE_CUSTOM_ID_START + MARSHAL_TYPE_CUSTOM_ID_OFFSET_STRUCT - MARSHAL_TYPE_CUSTOM_ID_GAP;
	buffers->ids[MARSHAL_BT_UNION] = MARSHAL_TYPE_CUSTOM_ID_START + MARSHAL_TYPE_CUSTOM_ID_OFFSET_UNION - MARSHAL_TYPE_CUSTOM_ID_GAP;
	buffers->ids[MARSHAL_BT_ENUM_ORDERD] = MARSHAL_TYPE_CUSTOM_ID_START + MARSHAL_TYPE_CUSTOM_ID_OFFSET_ENUM_ORDERD - MARSHAL_TYPE_CUSTOM_ID_GAP;
	buffers->ids[MARSHAL_BT_ENUM_UNORDERD] = MARSHAL_TYPE_CUSTOM_ID_START + MARSHAL_TYPE_CUSTOM_ID_OFFSET_ENUM_UNORDERD - MARSHAL_TYPE_CUSTOM_ID_GAP;
	buffers->layout_buffer_used = 0;
	buffers->pack_buffer_used = 0;
	buffers->types_used[MARSHAL_BT_STRUCT] = 0;
	buffers->types_used[MARSHAL_BT_UNION] = 0;
	buffers->types_used[MARSHAL_BT_ENUM_ORDERD] = 0;
	buffers->types_used[MARSHAL_BT_ENUM_UNORDERD] = 0;

	type_count = 0;
	s = string;
	while(TRUE)
	{
		read = (uint8)*s;
		if(parse_lookup[read >> 6] & ((uint64)1 << ((uint64)read & (uint64)63)))
		{
			switch(read)
			{
				case '\0' :
				goto end;
				case ';' :
				case '#' :
				case ',' :
					type_count++;
					s++;
				break;
				case '[' :
					compute_count++;
					s++;
				break;
				case 's' :
					if(s[1] == 't' && 
						s[2] == 'r' && 
						s[3] == 'u' && 
						s[4] == 'c' && 
						s[5] == 't' && 
						(s[6] < 'a' || s[6] > 'z') && 
						(s[6] < 'A' || s[6] > 'Z') && 
						(s[6] < '0' || s[6] > '9') && 
						s[6] != '_' &&
						(s == string || (
						(s[-1] < 'a' || s[-1] > 'z') && 
						(s[-1] < 'A' || s[-1] > 'Z') && 
						(s[-1] < '0' || s[-1] > '9') && 
						s[-1] != '_')))
					{
						buffers->ids[MARSHAL_BT_STRUCT] += MARSHAL_TYPE_CUSTOM_ID_GAP;
						s += sizeof("struct") - 1;
					}else
						while(marshal_parser_name_lookup[*s >> 6] & ((uint64)1 << ((uint64)*s & (uint64)63)))
							s++;
				break;
				case 'u' :
					if(s[1] == 'n' && 
						s[2] == 'i' && 
						s[3] == 'o' && 
						s[4] == 'n' && 
						(s[5] < 'a' || s[5] > 'z') && 
						(s[5] < 'A' || s[5] > 'Z') && 
						(s[5] < '0' || s[5] > '9') && 
						s[5] != '_')
					{
						buffers->ids[MARSHAL_BT_UNION] += MARSHAL_TYPE_CUSTOM_ID_GAP;
						s += sizeof("union") - 1;
					}else
						while(marshal_parser_name_lookup[*s >> 6] & ((uint64)1 << ((uint64)*s & (uint64)63)))
							s++;
				break;
				case 'e' :
					if(string[1] == 'n' && 
						string[2] == 'u' && 
						string[3] == 'm' && 
						(string[4] < 'a' || string[4] > 'z') && 
						(string[4] < 'A' || string[4] > 'Z') && 
						(string[4] < '0' || string[4] > '9') && 
						string[4] != '_')
					{
						buffers->ids[MARSHAL_BT_ENUM_ORDERD] += MARSHAL_TYPE_CUSTOM_ID_GAP;
						s += sizeof("enum") - 1;
					}else
						while(marshal_parser_name_lookup[*s >> 6] & ((uint64)1 << ((uint64)*s & (uint64)63)))
							s++;
				break;
				default :
					if(marshal_parser_name_lookup[*s >> 6] & ((uint64)1 << ((uint64)*s & (uint64)63)))
					{
						s++;
						while(marshal_parser_name_lookup[*s >> 6] & ((uint64)1 << ((uint64)*s & (uint64)63)))
							s++;
					}else 
						s++;		
				break;		

			}
		}else
			s++;
	}
	end :
	string_length = s - string;
	packed_size = (string_length << 2); // length of the output can at most expand four times by converting 1,2,3 to 64 bit values.
	if(memory_layout)
	{
		layout_size = type_count * (7 + sizeof(buffers->types)) + compute_count * MARSHAL_PARSER_LAYOUT_COMPUTE_SIZE_MAX; // the largest possible number of computes
		size = sizeof(MarshalHandleHeader) + ((packed_size + layout_size) << 1);
		size = (size + (sizeof(void *) << 1) - 1) & ~((sizeof(void *) << 1) - 1);
		size = (size + (sizeof(int64) << 1) - 1) & ~((sizeof(int64) << 1) - 1);
		buffers->allocation_size = size;
		buffer = malloc(size);
		if(buffer == NULL)
			return FALSE;
		buffers->layout_buffer = &buffer[packed_size];
	}else
	{
		layout_size = 0;
		size = type_count * sizeof(buffers->types) + sizeof(MarshalHandleHeader) + (packed_size << 1) + expected_data_size;
		size = (size + (sizeof(void *) << 1) - 1) & ~((sizeof(void *) << 1) - 1);
		size = (size + (sizeof(int64) << 1) - 1) & ~((sizeof(int64) << 1) - 1);
		buffers->allocation_size = size;
		buffer = malloc(size);
		if(buffer == NULL)
			return FALSE;
		buffers->layout_buffer = NULL;
	}
	buffers->pack_buffer = buffer;

	buffers->types = &buffer[size >> 1];
	buffers->type_count = 0;
	return TRUE;
}




MarshalHandleHeader *marshal_parser_from_c_code(char *string, size_t expected_data_size, boolean memory_layout)
{
	MarshalParseBuffers buffers;
	MarshalParserMember member;
	MarshalHandleHeader *h;
	MarshalAllocationID id;
	volatile int x = 0;
	char *s;

	if(!marshal_parser_allocate(&buffers, string, expected_data_size, memory_layout))
	{
		printf("Marshal Error: Parser out of memory\n");
		return NULL;
	}

	marshal_parser(string, &buffers);

	for(s = string; s != NULL && *s != '\0'; s = marshal_parser_member(s, &member, &buffers));
	if(s == NULL)
	{
		free(buffers.pack_buffer);
		return NULL;
	}
	h = marshal_parser_rearrange(&buffers);
	marshal_allocation_allocate(h, 1, MARSHAL_TYPE_ROOT_STRUCT, &id, NULL, 0, TRUE);
	return h;
}

void marshal_parser_expression_test();
void marshal_expression_parser_test();

void marshal_parser_fuzz_tester(char *string)
{
	MarshalHandleHeader *h;
	uint i, character, length, test_count = 0;
	char save;
	string = f_text_copy_allocate(string);
	for(length = 0; string[length] != '\0'; length++);
	for(character = 0; character < 128; character++)
	{
		for(i = 0; i < length; i++)
		{
			save = string[i];
	//		string[i] = character;
			h = marshal_parser_from_c_code(string, 1024, TRUE);
			if(h != NULL)
				marshal_handle_free(h);
			string[i] = save; 
			test_count++;
		}
	}
	printf("Fuzzer tested %u permutations\n", test_count);	
}

void marshal_parser_perfomance_tester(char *string)
{
	MarshalHandleHeader *h;
	uint i, length = 5000000;

	for(i = 0; i < length; i++)
	{
		h = marshal_parser_from_c_code(string, 1024, TRUE);
		if(h != NULL)
			marshal_handle_free(h);
	}

	printf("Perfomance tested %u loops\n", length);	
}


void marshal_parser_test()
{
	MarshalParserMember member;
	MarshalHandleHeader *h;
	uint i, semicolon, type_count = 0;
	char  *s, *string = 
	"#define SOMETHING_ELSE 25\n"
	"#define SOMETHING SOMETHING_ELSE\n"
	"enum : uint16{\n"
	"ONE = SOMETHING_ELSE,\n"
	"TWO = 7274,\n"
	"THREE = 0xFF\n"
	"}MyEnum;\n"
	"typedef union{\n"
	"	char *text; /* My comment! */ : 4\n"
	"	int8 **hello; /* My comment! */ : 6\n"
	"	uint16 world[4] = {36, 39, 0, 73} #kg;\n"
	"}MyUnion;\n"
	"struct{\n"
	"struct{\n"
	"	char *[72]hi;\n"
	"	uint array_length;\n"
	"	uint8 *[array_length * 2 + 5]array;\n"
	"	char text[SOMETHING] = \"hello\";\n"
	"}InternalStruct;\n"	
	"	float *hi;\n"
	"	float convert = x * 3.0 + 5.0;\n"
	"	char text[SOMETHING * 4] = \"hello\";\n"
	"}MyOtherStruct;\n"	;

	char  *image = 
	"typedef struct{\n"
	"	float red;\n"
	"	float green;\n"
	"	float blue;\n"
	"}Pixel;\n"
	"\n"
	"typedef struct{\n"
	"	int x_size;\n"
	"	int y_size;\n"
	"	Pixel *[x_size][y_size]pixels;\n"
	"}MyOtherStruct;\n";


	char  *flex = 
	"typedef struct{\n"
	"	uint length;\n"
	"	uint16 array[length];\n"
	"}String;\n";

	char  *poly_morph = 

	"typedef struct{\n"
	"	int identifyer;\n"
	"	float content;\n"
	"}MyStructA;\n"
	"typedef struct{\n"
	"	int identifyer;\n"
	"	int content;\n"
	"}MyStructB;\n"
	"typedef union{\n"
	"	MyStructA a : 3;\n"
	"	MyStructB b : 5;\n"
	"}MyUnion;\n"
	"typedef struct{\n"
	"	int union_type;\n"
	"	MyUnion my_union : union_type;\n"
	"}MyOtherStruct;\n";



	char  *init = 
	"#define SOMETHING 7\n"
	"enum : uint16{\n"
	"ONE = SOMETHING,\n"
	"TWO = 7274,\n"
	"THREE = 0xFF\n"
	"}MyEnum;\n"
	"typedef struct{\n"
	"	int protect = 32;\n"
	"	int integer_array[4] = {THREE * 5, 6.3, 4 - 2, SOMETHING};\n"
	"	float protect = 3.14;\n"
	"	float float_array[4] = {32, TWO, 4 - 2, SOMETHING};\n"
	"}MyStruct;\n";

	char  *faulty = 
	"#define SOMETHING 7\n"
	"enum : uint16{\n"
	"ONE = SOMETHING,\n"
	"TWO = 7274,\n"
	"THREE = 0xFF\n"
	"}MyEnum;\n"
	"typedef struct{\n"
	"	int *test;\n"
	"	int integer_array[test] = {THREE * 5, 6.3, 4 - 2, SOMETHING};\n"
	"	float protect = 3.14;\n"
	"	float float_array[4] = {32, TWO, 4 - 2, SOMETHING};\n"
	"}MyStruct;\n";


/*
typedef struct{
	uint content;
	union{
		SomeStruct *a;
		SomeOtherStruct *b;
	}MyUnion;
}MyStruct;

typedef struct{
	uint content;
	union{
		SomeStruct *a : 10;
		SomeOtherStruct *b : 12;
	}MyUnion : content;
}MyStruct;
*/

//marshal_expression_parser_test();
//exit(0);



	printf("%s", faulty);
	printf("------------------------------------\n");

	h = marshal_parser_from_c_code(faulty, 1024, TRUE);
	if(h != NULL)
	{
		marshal_print(h, NULL, FALSE);
		marshal_handle_free(h);
	}

//	for(s = string; *s != 0; s = marshal_parser_member(s, &member, h, types, type_count));


//	marshal_parser_struct(string);
	string = NULL;
}

/*
                  const uint64 marshal_parser_name_lookup[4];

#define MARSHAL_SKIP_WHITE_SPACE(text) for(;*text <= ' ' && *text != 0; text++);

unsigned char *skip_token_a(unsigned char *s)
{
	const long long lookup[4] = {287948901175001088, 576460745995190270, 0, 0};
	for(;lookup[(uint64)*s >> 6] & ((uint64)1 << ((uint64)*s & (uint64)63)); s++);
	return s;
}

unsigned char *skip_token_b(unsigned char *s)
{
	for(;(*s >= 'A' && *s <= 'Z') || 
		(*s >= 'a' && *s <= 'z') || 
		(*s >= '0' && *s <= '9') || 
		*s == '_' || 
		*s == '\0'; s++);
	return s;
}

#define MARSHAL_SKIP_NUMBER(text) for(;(*text >= '0' && *text <= '9') || *text == '.'; text++);
#define MARSHAL_COPY_NAME(buffer, text, buffer_size) for(i = 0; i < buffer_size - 1 && ((*text >= 'A' && *text <= 'Z') || (*text >= 'a' && *text <= 'z') || (*text >= '0' && *text <= '9') || *text == '_'); text++) buffer[i++] = *text; buffer[i] = '\0';




*/



#endif