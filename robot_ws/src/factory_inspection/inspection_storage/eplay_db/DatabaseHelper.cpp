#include "DatabaseHelper.h"

_Field_::_Field_(const _Field_& field)
{
    Name = field.Name;
    Size = field.Size;
    Condition = field.Condition;
    Type = field.Type;
    Attr = field.Attr;
    Default = field.Default;
    Check = field.Check;
}

_Field_& _Field_::operator=(const _Field_& field)
{
    if (this != &field) {
        Name = field.Name;
    Size = field.Size;
    Condition = field.Condition;
        Type = field.Type;
        Attr = field.Attr;
        Default = field.Default;
        Check = field.Check;
    }
    return *this;
}

